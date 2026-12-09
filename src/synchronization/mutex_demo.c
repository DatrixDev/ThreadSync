/*
 * mutex_demo.c - Module 4: Mutex Synchronization.
 *
 * Why a mutex: the critical section reads the shared ledger, works for a
 * while and writes the new value back. If two threads are inside at the same
 * time they both read the same old value and one update is lost. A mutex
 * guarantees MUTUAL EXCLUSION: at most one thread executes the critical
 * section; the others block inside pthread_mutex_lock() (they do not spin).
 *
 * Instrumentation:
 *   occupancy      - atomic counter incremented on entry, decremented on exit;
 *                    its maximum must be 1 when the mutex is used;
 *   wait time      - measured from the lock request to the acquisition;
 *   trylock fails  - pthread_mutex_trylock() returned EBUSY (contention).
 * The ledger value is a C11 atomic accessed with relaxed load/store only so
 * that mode NONE (no mutex) has no undefined behaviour; with the mutex, the
 * lock/unlock pair already provides all the ordering that is needed.
 */
#include "mutex_demo.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Mutex"
#define TRYLOCK_MAX_ATTEMPTS 50

static const char *const MODE_NAMES[] = { "compare", "lock", "trylock", "none" };

const char *mtx_mode_name(mtx_mode_t mode)
{
    if ((int)mode < 0 || mode > MTX_MODE_NONE)
        return "?";
    return MODE_NAMES[mode];
}

void mtx_default_config(mtx_config_t *cfg)
{
    cfg->threads = 6;
    cfg->iterations = 40;
    cfg->hold_us = 3000;
    cfg->think_us = 2000;
    cfg->mode = MTX_MODE_COMPARE;
}

int mtx_validate(const mtx_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->threads < 1 || cfg->threads > TS_MAX_DEMO_THREADS) {
        snprintf(err, errlen, "Số luồng phải từ 1 đến %d", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->iterations < 1 || cfg->iterations > 100000) {
        snprintf(err, errlen, "Số vòng lặp phải từ 1 đến 100000");
        return EINVAL;
    }
    if (cfg->hold_us < 0 || cfg->hold_us > 200000 || cfg->think_us < 0 ||
        cfg->think_us > 200000) {
        snprintf(err, errlen, "Thời gian giữ khóa và nghỉ phải từ 0 đến 200000 µs");
        return EINVAL;
    }
    if ((int)cfg->mode < 0 || cfg->mode > MTX_MODE_NONE) {
        snprintf(err, errlen, "Chế độ không hợp lệ");
        return EINVAL;
    }
    return 0;
}

typedef struct {
    pthread_mutex_t lock;          /* the mutex under study            */
    mtx_mode_t      mode;
    int             iterations;
    int             hold_us;
    int             think_us;
    atomic_long     ledger;        /* shared resource                  */
    atomic_int      occupancy;     /* threads inside the critical sect.*/
    atomic_int      max_occupancy;
    atomic_long     overlaps;
    atomic_int      waiting;       /* threads blocked in lock()        */
    atomic_long     fallback_locks;
} mtx_shared_t;

typedef struct {
    mtx_shared_t     *sh;
    int               id;
    int               monitor_id;
    mtx_thread_stat_t stat;
} mtx_worker_t;

static void acquire(mtx_worker_t *w)
{
    mtx_shared_t *sh = w->sh;
    if (sh->mode == MTX_MODE_LOCK) {
        int now_waiting = atomic_fetch_add(&sh->waiting, 1) + 1;
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "Đang chờ pthread_mutex_lock()");
        monitor_set_note(1, "Số luồng chờ mutex: %d", now_waiting);
        TS_PT_CHECK(pthread_mutex_lock(&sh->lock));
        atomic_fetch_sub(&sh->waiting, 1);
    } else if (sh->mode == MTX_MODE_TRYLOCK) {
        int attempts = 0;
        for (;;) {
            int rc = pthread_mutex_trylock(&sh->lock);
            if (rc == 0)
                break;
            if (rc != EBUSY)
                TS_FATAL("pthread_mutex_trylock thất bại: %d", rc);
            w->stat.try_failures++; /* lock busy: contention */
            if (++attempts >= TRYLOCK_MAX_ATTEMPTS) {
                /* Give up retrying and block: avoids an endless retry loop. */
                atomic_fetch_add(&sh->fallback_locks, 1);
                monitor_set_state(w->monitor_id, TS_THREAD_WAITING,
                                  "trylock thất bại %d lần, chuyển sang lock()", attempts);
                TS_PT_CHECK(pthread_mutex_lock(&sh->lock));
                break;
            }
            monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "trylock trả EBUSY (%d), đang làm việc khác", attempts);
            ts_sleep_us(100); /* "Công việc khác" before the next attempt */
        }
    }
    /* MTX_MODE_NONE: no synchronization at all */
}

static void *mtx_worker(void *p)
{
    mtx_worker_t *w = p;
    mtx_shared_t *sh = w->sh;
    logger_set_thread_name("Luồng-%02d", w->id);

    for (int i = 0; i < sh->iterations; i++) {
        if (ts_cancel_requested())
            break;
        uint64_t t0 = ts_now_ns();
        acquire(w);
        uint64_t waited = ts_now_ns() - t0;
        w->stat.wait_ns_total += waited;
        if (waited > w->stat.wait_ns_max)
            w->stat.wait_ns_max = waited;
        monitor_add_wait(w->monitor_id, waited);

        /* ---------------- critical section begins ---------------- */
        int inside = atomic_fetch_add(&sh->occupancy, 1) + 1;
        ts_atomic_max_int(&sh->max_occupancy, inside);
        if (inside > 1)
            atomic_fetch_add(&sh->overlaps, 1);
        long value = atomic_load_explicit(&sh->ledger, memory_order_relaxed);
        monitor_set_state(w->monitor_id, TS_THREAD_CRITICAL, "Đang giữ tài nguyên, số dư=%ld",
                          value);
        if (sh->mode == MTX_MODE_NONE)
            monitor_set_note(0, "Số luồng trong vùng tới hạn: %d", inside);
        else
            monitor_set_note(0, "Luồng giữ mutex: %02d", w->id);
        LOG_DEBUG(MOD, "Nhận tài nguyên sau %.3f ms (số dư=%ld)", ts_ns_to_ms(waited),
                  value);
        if (sh->hold_us > 0)
            ts_sleep_us((uint64_t)sh->hold_us); /* simulated work while holding the lock */
        atomic_store_explicit(&sh->ledger, value + 1, memory_order_relaxed);
        atomic_fetch_sub(&sh->occupancy, 1);
        /* ---------------- critical section ends ------------------ */

        if (sh->mode != MTX_MODE_NONE) {
            monitor_set_note(0, "Mutex đang rảnh");
            TS_PT_CHECK(pthread_mutex_unlock(&sh->lock));
        }
        w->stat.accesses++;
        monitor_add_ops(w->monitor_id, 1);
        monitor_add_progress(1);
        monitor_set_state(w->monitor_id, TS_THREAD_SLEEPING, "Công việc ngoài vùng tới hạn");
        if (sh->think_us > 0)
            ts_sleep_us((uint64_t)sh->think_us);
    }
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "%ld lượt truy cập", w->stat.accesses);
    return NULL;
}

static int run_mode(const mtx_config_t *cfg, mtx_mode_t mode, mtx_run_t *out)
{
    memset(out, 0, sizeof *out);
    out->mode = mode;
    out->threads = cfg->threads;
    out->expected = (long)cfg->threads * cfg->iterations;

    mtx_shared_t *sh = calloc(1, sizeof *sh);
    mtx_worker_t *workers = calloc((size_t)cfg->threads, sizeof *workers);
    pthread_t *tids = calloc((size_t)cfg->threads, sizeof *tids);
    if (sh == NULL || workers == NULL || tids == NULL) {
        free(sh);
        free(workers);
        free(tids);
        return ENOMEM;
    }
    /* Error-checking mutex: unlocking a mutex we do not own, or relocking it,
     * returns an error instead of silently corrupting state. */
    pthread_mutexattr_t attr;
    TS_PT_CHECK(pthread_mutexattr_init(&attr));
    TS_PT_CHECK(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK));
    int rc = pthread_mutex_init(&sh->lock, &attr);
    pthread_mutexattr_destroy(&attr);
    if (rc != 0) {
        free(sh);
        free(workers);
        free(tids);
        return rc;
    }
    sh->mode = mode;
    sh->iterations = cfg->iterations;
    sh->hold_us = cfg->hold_us;
    sh->think_us = cfg->think_us;
    atomic_init(&sh->ledger, 0);
    atomic_init(&sh->occupancy, 0);
    atomic_init(&sh->max_occupancy, 0);
    atomic_init(&sh->overlaps, 0);
    atomic_init(&sh->waiting, 0);
    atomic_init(&sh->fallback_locks, 0);

    LOG_INFO(MOD, "Chế độ %s: %d luồng x %d lượt vào vùng tới hạn", mtx_mode_name(mode),
             cfg->threads, cfg->iterations);
    uint64_t t0 = ts_now_ns();
    int created = 0;
    for (int i = 0; i < cfg->threads; i++) {
        workers[i].sh = sh;
        workers[i].id = i + 1;
        workers[i].monitor_id = monitor_register("mutex", "Luồng-%02d", i + 1);
        rc = pthread_create(&tids[i], NULL, mtx_worker, &workers[i]);
        if (rc != 0) {
            LOG_ERROR(MOD, "pthread_create thất bại (%d)", rc);
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    out->elapsed_ns = ts_now_ns() - t0;

    out->actual = atomic_load(&sh->ledger);
    out->max_occupancy = atomic_load(&sh->max_occupancy);
    out->overlap_events = atomic_load(&sh->overlaps);
    out->fallback_locks = atomic_load(&sh->fallback_locks);
    for (int i = 0; i < created; i++) {
        out->per_thread[i] = workers[i].stat;
        out->accesses += workers[i].stat.accesses;
        out->try_failures += workers[i].stat.try_failures;
        out->wait_ns_total += workers[i].stat.wait_ns_total;
        if (workers[i].stat.wait_ns_max > out->wait_ns_max)
            out->wait_ns_max = workers[i].stat.wait_ns_max;
    }
    TS_PT_CHECK(pthread_mutex_destroy(&sh->lock));
    LOG_INFO(MOD, "Chế độ %s: số dư %ld/%ld, đồng thời tối đa %d, tổng %.1f ms", mtx_mode_name(mode),
             out->actual, out->expected, out->max_occupancy, ts_ns_to_ms(out->elapsed_ns));
    free(sh);
    free(workers);
    free(tids);
    return rc;
}

int mtx_run(const mtx_config_t *cfg, mtx_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (mtx_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    mtx_mode_t modes[3];
    int count = 0;
    if (cfg->mode == MTX_MODE_COMPARE) {
        modes[count++] = MTX_MODE_NONE;
        modes[count++] = MTX_MODE_LOCK;
        modes[count++] = MTX_MODE_TRYLOCK;
    } else {
        modes[count++] = cfg->mode;
    }
    monitor_set_progress(0, (uint64_t)count * (uint64_t)cfg->threads * (uint64_t)cfg->iterations);
    for (int i = 0; i < count && !ts_cancel_requested(); i++) {
        monitor_set_status("Chế độ: %s", mtx_mode_name(modes[i]));
        int rc = run_mode(cfg, modes[i], &res->runs[res->count]);
        if (rc != 0)
            return rc;
        res->count++;
    }
    res->cancelled = ts_cancel_requested();
    monitor_set_status("Hoàn tất");
    return 0;
}

void mtx_report(const mtx_config_t *cfg, const mtx_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Cấu hình");
    report_kv(rep, "Số luồng x số lượt vào", "%d x %d", cfg->threads, cfg->iterations);
    report_kv(rep, "Thời gian giữ khóa", "%d us", cfg->hold_us);
    report_kv(rep, "Công việc ngoài vùng tới hạn", "%d us", cfg->think_us);
    report_kv(rep, "Loại mutex", "PTHREAD_MUTEX_ERRORCHECK");
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Đã hủy, chỉ có số liệu một phần");

    report_header(rep, "So sánh");
    report_line(rep, RPT_TABLE_HEAD, "%-8s %8s %8s %6s %8s %10s %10s %10s %9s", "CHẾ ĐỘ",
                "DỰ KIẾN", "THỰC TẾ", "TỐI ĐA", "CHỒNG LẤN", "CHỜ TB ms", "CHỜ MAX ms", "LỖI THỬ",
                "TỔNG ms");
    for (int i = 0; i < res->count; i++) {
        const mtx_run_t *r = &res->runs[i];
        double avg = r->accesses > 0 ? ts_ns_to_ms(r->wait_ns_total) / (double)r->accesses : 0;
        report_line(rep, RPT_TABLE_ROW, "%-8s %8ld %8ld %6d %8ld %10.3f %10.3f %10ld %9.1f",
                    mtx_mode_name(r->mode), r->expected, r->actual, r->max_occupancy,
                    r->overlap_events, avg, ts_ns_to_ms(r->wait_ns_max), r->try_failures,
                    ts_ns_to_ms(r->elapsed_ns));
    }

    for (int i = 0; i < res->count; i++) {
        const mtx_run_t *r = &res->runs[i];
        report_header(rep, "Chế độ %s", mtx_mode_name(r->mode));
        if (r->mode == MTX_MODE_NONE) {
            if (r->max_occupancy > 1 || r->actual != r->expected)
                report_line(rep, RPT_WARN, "Khi thiếu mutex, tối đa %d luồng cùng vào vùng tới hạn và mất %ld cập nhật.", r->max_occupancy,
                            r->expected - r->actual);
            else
                report_line(rep, RPT_NOTE, "Lần này chưa thấy vi phạm. Có thể tăng thời gian giữ khóa để quan sát tranh chấp.");
        } else if (!res->cancelled) {
            report_check(rep, r->max_occupancy == 1, "Loại trừ lẫn nhau được bảo đảm, tối đa %d luồng trong vùng tới hạn.",
                         r->max_occupancy);
            report_check(rep, r->actual == r->expected, "Số dư đúng, bằng %ld",
                         r->actual);
            if (r->mode == MTX_MODE_TRYLOCK)
                report_kv(rep, "Số lần trylock báo bận / chuyển sang chờ", "%ld / %ld", r->try_failures,
                          r->fallback_locks);
        }
        report_line(rep, RPT_TABLE_HEAD, "  %-10s %9s %12s %12s %8s", "LUỒNG", "SỐ LƯỢT",
                    "TỔNG CHỜ ms", "CHỜ MAX ms", "LỖI THỬ");
        for (int t = 0; t < r->threads && t < TS_MAX_DEMO_THREADS; t++)
            report_line(rep, RPT_TABLE_ROW, "  Luồng-%02d  %9ld %12.3f %12.3f %8ld", t + 1,
                        r->per_thread[t].accesses, ts_ns_to_ms(r->per_thread[t].wait_ns_total),
                        ts_ns_to_ms(r->per_thread[t].wait_ns_max),
                        r->per_thread[t].try_failures);
    }
    report_line(rep, RPT_NOTE, "Tranh chấp làm tăng thời gian chờ. Khi phần lớn thời gian nằm trong vùng tới hạn, tổng thời gian xấp xỉ số luồng nhân số lượt vào nhân thời gian giữ khóa.");
}
