/*
 * thread_manager.c - Module 1: Thread Creation and Management.
 *
 * Lifecycle shown for every thread:
 *   NEW (argument prepared) -> RUNNING (pthread_create succeeded)
 *   -> FINISHED (thread function returned) -> JOINED (pthread_join collected
 *   the result). A thread that could not be created is marked FAILED.
 *
 * Ownership rules (who frees what):
 *   - worker_arg_t array: owned by the creator; freed only after every thread
 *     that received a pointer into it has been joined;
 *   - worker_result_t: allocated by the thread, returned through
 *     pthread_join(), freed by the joiner (ownership transfer);
 *   - detach latch: shared by the creator and the detached thread, freed by
 *     whichever drops the last reference (atomic reference count).
 */
#include "thread_manager.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#if TS_HAVE_FORK
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define MOD "Số luồng"
#define WORK_STEPS 10

typedef struct {
    int         logical_id;
    int         monitor_id;
    long        iterations;
    int         step_delay_ms;
    atomic_int *active;
    atomic_int *peak;
} worker_arg_t;

typedef struct {
    uint64_t sum;
    uint64_t elapsed_ns;
    long     pid;
    bool     cancelled;
} worker_result_t;

static const char *const LIFE_NAMES[] = { "MỚI", "ĐANG CHẠY", "ĐÃ XONG", "ĐÃ THU HỒI", "THẤT BẠI" };

const char *thrmgr_life_name(thrmgr_life_t life)
{
    if ((int)life < 0 || life > THR_LIFE_FAILED)
        return "?";
    return LIFE_NAMES[life];
}

void thrmgr_default_config(thrmgr_config_t *cfg)
{
    cfg->thread_count = 8;
    cfg->iterations = 2000000;
    cfg->step_delay_ms = 40;
    cfg->detach_demo = true;
    cfg->process_demo = true;
}

int thrmgr_validate(const thrmgr_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->thread_count < 1 || cfg->thread_count > TS_MAX_DEMO_THREADS) {
        snprintf(err, errlen, "Số luồng phải từ 1 đến %d", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->iterations < 1 || cfg->iterations > 50000000L) {
        snprintf(err, errlen, "Số vòng lặp phải từ 1 đến 50000000");
        return EINVAL;
    }
    if (cfg->step_delay_ms < 0 || cfg->step_delay_ms > 1000) {
        snprintf(err, errlen, "Độ trễ mỗi bước phải từ 0 đến 1000 ms");
        return EINVAL;
    }
    return 0;
}

/* Expected result of thread `id`: sum_{k=1..n} k * id = id * n(n+1)/2. */
static uint64_t expected_sum(int id, long n)
{
    uint64_t un = (uint64_t)n;
    return (uint64_t)id * (un * (un + 1) / 2);
}

static void *worker_main(void *p)
{
    worker_arg_t *a = p; /* argument passed through pthread_create() */
    logger_set_thread_name("Luồng-%02d", a->logical_id);

    int now_active = atomic_fetch_add(a->active, 1) + 1;
    ts_atomic_max_int(a->peak, now_active);
    monitor_set_state(a->monitor_id, TS_THREAD_RUNNING, "Đã bắt đầu, tiến độ 0%%");
    LOG_DEBUG(MOD, "Bắt đầu với id=%d, số vòng lặp=%ld", a->logical_id,
              a->iterations);

    uint64_t t0 = ts_now_ns();
    uint64_t factor = (uint64_t)a->logical_id;
    long chunk = (a->iterations + WORK_STEPS - 1) / WORK_STEPS;
    uint64_t sum = 0;
    long k = 1;
    bool cancelled = false;
    for (int step = 0; step < WORK_STEPS && k <= a->iterations; step++) {
        long end = k + chunk - 1;
        if (end > a->iterations)
            end = a->iterations;
        long start = k;
        for (; k <= end; k++)
            sum += (uint64_t)k * factor;
        monitor_add_ops(a->monitor_id, (uint64_t)(end - start + 1));
        if (a->step_delay_ms > 0) {
            monitor_set_state(a->monitor_id, TS_THREAD_SLEEPING, "Xong bước %d/%d, đang nghỉ",
                              step + 1, WORK_STEPS);
            if (!ts_pause_ms((uint64_t)a->step_delay_ms)) {
                cancelled = true;
                break;
            }
        }
        monitor_set_state(a->monitor_id, TS_THREAD_RUNNING, "Đang tính %d%%",
                          (step + 1) * 100 / WORK_STEPS);
    }

    worker_result_t *r = malloc(sizeof *r);
    if (r != NULL) {
        r->sum = sum;
        r->elapsed_ns = ts_now_ns() - t0;
        r->pid = ts_process_id();
        r->cancelled = cancelled;
    }
    monitor_set_state(a->monitor_id, TS_THREAD_FINISHED, "Tổng trả về %llu",
                      (unsigned long long)sum);
    LOG_DEBUG(MOD, "Hoàn tất, trả kết quả %llu", (unsigned long long)sum);
    atomic_fetch_sub(a->active, 1);
    return r; /* same as pthread_exit(r): the value is delivered to pthread_join() */
}

/* ------------------------------------------------------------------ */
/* pthread_detach() demonstration with a reference-counted latch.       */
/* ------------------------------------------------------------------ */

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  done_cv;
    bool            done;
    uint64_t        value;
    long            n;
    int             monitor_id;
    atomic_int      refs; /* creator + detached thread */
} detach_latch_t;

static void latch_release(detach_latch_t *l)
{
    /* The last owner destroys the synchronization objects and frees memory,
     * so neither side can touch freed memory, whatever the timing. */
    if (atomic_fetch_sub(&l->refs, 1) == 1) {
        pthread_cond_destroy(&l->done_cv);
        pthread_mutex_destroy(&l->lock);
        free(l);
    }
}

static void *detached_main(void *p)
{
    detach_latch_t *l = p;
    logger_set_thread_name("Luồng tách");
    monitor_set_state(l->monitor_id, TS_THREAD_RUNNING, "Luồng tách đang tính");
    uint64_t sum = 0;
    for (long k = 1; k <= l->n; k++)
        sum += (uint64_t)k;
    monitor_set_state(l->monitor_id, TS_THREAD_FINISHED, "Luồng tách đã xong, đang báo hiệu");

    /* Nobody can join a detached thread, so completion is reported through
     * a condition variable. */
    ts_lock(&l->lock);
    l->value = sum;
    l->done = true;
    ts_cond_signal(&l->done_cv);
    ts_unlock(&l->lock);
    latch_release(l);
    return NULL; /* resources of a detached thread are reclaimed automatically */
}

static void run_detach_demo(thrmgr_result_t *res)
{
    detach_latch_t *l = calloc(1, sizeof *l);
    if (l == NULL) {
        LOG_ERROR(MOD, "Không đủ bộ nhớ để minh họa luồng tách");
        return;
    }
    bool mutex_ready = pthread_mutex_init(&l->lock, NULL) == 0;
    if (!mutex_ready || pthread_cond_init(&l->done_cv, NULL) != 0) {
        if (mutex_ready)
            pthread_mutex_destroy(&l->lock);
        LOG_ERROR(MOD, "Không thể khởi tạo bộ đồng bộ cho luồng tách");
        free(l);
        return;
    }
    l->n = 1000000;
    l->monitor_id = monitor_register("Tách", "Luồng tách");
    atomic_init(&l->refs, 2);
    res->detach_expected = (uint64_t)l->n * (uint64_t)(l->n + 1) / 2;

    pthread_t tid;
    int rc = pthread_create(&tid, NULL, detached_main, l);
    if (rc != 0) {
        LOG_ERROR(MOD, "Không tạo được luồng tách (%d)", rc);
        atomic_store(&l->refs, 1);
        latch_release(l);
        return;
    }
    res->detach_ran = true;
    rc = pthread_detach(tid);
    if (rc != 0) {
        LOG_ERROR(MOD, "pthread_detach thất bại (%d)", rc);
        TS_PT_CHECK(pthread_join(tid, NULL));
        res->detach_ran = false;
    } else
        LOG_INFO(MOD, "Đã tách luồng, tài nguyên sẽ tự thu hồi khi luồng kết thúc");

    ts_lock(&l->lock);
    uint64_t deadline = ts_now_ns() + 10ULL * TS_NS_PER_SEC;
    while (!l->done) {
        uint64_t now = ts_now_ns();
        if (now >= deadline)
            break;
        struct timespec dl;
        ts_deadline_after(CLOCK_REALTIME, deadline - now, &dl);
        int wrc = pthread_cond_timedwait(&l->done_cv, &l->lock, &dl);
        if (wrc != 0 && wrc != ETIMEDOUT)
            TS_FATAL("pthread_cond_timedwait thất bại: %d", wrc);
    }
    res->detach_completed = l->done;
    res->detach_value = l->value;
    ts_unlock(&l->lock);
    latch_release(l);
}

/* ------------------------------------------------------------------ */
/* Process vs Thread: same variable, shared (thread) or copied (fork).  */
/* ------------------------------------------------------------------ */

static void *probe_thread(void *p)
{
    long *probe = p;
    *probe = 999; /* visible to the creator: threads share the address space */
    return NULL;
}

static void run_process_demo(thrmgr_result_t *res)
{
    long probe = 1;
    pthread_t tid;
    if (pthread_create(&tid, NULL, probe_thread, &probe) == 0) {
        TS_PT_CHECK(pthread_join(tid, NULL)); /* join = happens-before: safe read */
        res->thread_probe_after = probe;
    }
#if TS_HAVE_FORK
    res->process_supported = true;
    probe = 1;
    int fds[2];
    if (pipe(fds) != 0) {
        LOG_ERROR(MOD, "pipe thất bại: errno %d", errno);
        return;
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        LOG_ERROR(MOD, "fork thất bại: errno %d", errno);
        close(fds[0]);
        close(fds[1]);
        return;
    }
    if (pid == 0) {
        /* Child process. The parent is multi-threaded, so only
         * async-signal-safe functions (write, _exit) are used here. */
        probe = 999;
        long value = probe;
        ssize_t w = write(fds[1], &value, sizeof value);
        (void)w;
        _exit(0);
    }
    close(fds[1]);
    long child_value = 0;
    ssize_t n;
    do {
        n = read(fds[0], &child_value, sizeof child_value);
    } while (n < 0 && errno == EINTR);
    close(fds[0]);
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    res->process_ran = waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
                       n == (ssize_t)sizeof child_value;
    res->process_probe_child = child_value;
    res->process_probe_parent = probe; /* still 1: the child changed its own copy */
    res->child_pid = (long)pid;
    LOG_INFO(MOD, "fork(): tiến trình con %ld ghi 999 vào bản sao, tiến trình cha vẫn thấy %ld",
             (long)pid, probe);
#else
    res->process_supported = false;
#endif
}

int thrmgr_run(const thrmgr_config_t *cfg, thrmgr_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (thrmgr_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    int n = cfg->thread_count;
    res->thread_count = n;
    res->pid = ts_process_id();

    pthread_t *tids = calloc((size_t)n, sizeof *tids);
    worker_arg_t *args = calloc((size_t)n, sizeof *args);
    bool *started = calloc((size_t)n, sizeof *started);
    if (tids == NULL || args == NULL || started == NULL) {
        free(tids);
        free(args);
        free(started);
        return ENOMEM;
    }
    atomic_int active;
    atomic_int peak;
    atomic_init(&active, 0);
    atomic_init(&peak, 0);
    monitor_set_progress(0, (uint64_t)n);
    monitor_set_status("Đang tạo %d luồng bằng pthread_create()", n);
    LOG_INFO(MOD, "Tiến trình %ld tạo %d luồng", res->pid, n);

    uint64_t t0 = ts_now_ns();
    for (int i = 0; i < n; i++) {
        thrmgr_thread_info_t *info = &res->threads[i];
        info->logical_id = i + 1;
        info->life = THR_LIFE_NEW;
        info->expected_sum = expected_sum(i + 1, cfg->iterations);
        args[i].logical_id = i + 1;
        args[i].iterations = cfg->iterations;
        args[i].step_delay_ms = cfg->step_delay_ms;
        args[i].active = &active;
        args[i].peak = &peak;
        args[i].monitor_id = monitor_register("Luồng", "Luồng-%02d", i + 1);
        int rc = pthread_create(&tids[i], NULL, worker_main, &args[i]);
        if (rc != 0) {
            info->life = THR_LIFE_FAILED;
            res->create_failures++;
            monitor_set_state(args[i].monitor_id, TS_THREAD_ABORTED, "pthread_create gặp lỗi %d", rc);
            LOG_WARN(MOD, "Không tạo được luồng %02d (lỗi %d)", i + 1, rc);
            continue;
        }
        started[i] = true;
        info->life = THR_LIFE_RUNNING;
        res->created++;
    }
    LOG_INFO(MOD, "Đã tạo %d luồng, %d lỗi, đang chờ thu hồi", res->created, res->create_failures);
    monitor_set_status("Đang chờ các luồng bằng pthread_join()");

    bool cancelled = false;
    for (int i = 0; i < n; i++) {
        if (!started[i])
            continue;
        void *ret = NULL;
        TS_PT_CHECK(pthread_join(tids[i], &ret));
        thrmgr_thread_info_t *info = &res->threads[i];
        info->life = THR_LIFE_JOINED;
        res->joined++;
        monitor_set_state_keep(args[i].monitor_id, TS_THREAD_JOINED);
        monitor_add_progress(1);
        if (ret != NULL) {
            worker_result_t *r = ret;
            info->result_received = true;
            info->result_sum = r->sum;
            info->elapsed_ns = r->elapsed_ns;
            info->pid_seen = r->pid;
            if (r->cancelled)
                cancelled = true;
            else
                res->completed++;
            free(r); /* the joiner owns the returned memory */
        }
    }
    res->total_ns = ts_now_ns() - t0;
    res->peak_active = atomic_load(&peak);
    res->active_at_end = atomic_load(&active);

    res->same_pid = true;
    res->sums_ok = true;
    for (int i = 0; i < n; i++) {
        const thrmgr_thread_info_t *info = &res->threads[i];
        if (!info->result_received)
            continue;
        if (info->pid_seen != res->pid)
            res->same_pid = false;
        res->total_sum += info->result_sum;
        res->expected_total += info->expected_sum;
        if (info->result_sum != info->expected_sum)
            res->sums_ok = false;
    }
    res->cancelled = cancelled || ts_cancel_requested();

    free(tids);
    free(args);
    free(started);

    if (!res->cancelled && cfg->detach_demo) {
        monitor_set_status("Minh họa tách luồng với pthread_detach()");
        run_detach_demo(res);
    }
    if (!res->cancelled && cfg->process_demo) {
        monitor_set_status("So sánh tiến trình và luồng");
        run_process_demo(res);
    }
    monitor_set_status("Hoàn tất");
    LOG_INFO(MOD, "Tạo %d, thu hồi %d, hoàn tất %d, hoạt động đồng thời cao nhất %d", res->created, res->joined,
             res->completed, res->peak_active);
    return 0;
}

void thrmgr_report(const thrmgr_config_t *cfg, const thrmgr_result_t *res, ts_report_t *rep)
{
    char buf[64];
    report_header(rep, "Cấu hình");
    report_kv(rep, "Số luồng yêu cầu", "%d", cfg->thread_count);
    report_kv(rep, "Số vòng lặp mỗi luồng", "%ld", cfg->iterations);
    report_kv(rep, "Công việc của luồng i", "sum_{k=1..n} k*i = i*n(n+1)/2");

    report_header(rep, "Thống kê luồng");
    report_kv(rep, "Đã tạo (pthread_create)", "%d", res->created);
    report_kv(rep, "Tạo thất bại", "%d", res->create_failures);
    report_kv(rep, "Đã thu hồi (pthread_join)", "%d", res->joined);
    report_kv(rep, "Hoàn tất và có kết quả", "%d", res->completed);
    report_kv(rep, "Số luồng hoạt động đồng thời cao nhất", "%d", res->peak_active);
    report_kv(rep, "Số luồng còn chạy khi kết thúc", "%d", res->active_at_end);
    ts_format_duration(res->total_ns, buf, sizeof buf);
    report_kv(rep, "Tổng thời gian từ tạo đến thu hồi", "%s", buf);

    report_header(rep, "Kết quả từng luồng qua pthread_join()");
    report_line(rep, RPT_TABLE_HEAD, "%-10s %-9s %20s %20s %-4s %12s", "LUỒNG", "TRẠNG THÁI",
                "KẾT QUẢ", "DỰ KIẾN", "OK", "THỜI GIAN");
    for (int i = 0; i < res->thread_count; i++) {
        const thrmgr_thread_info_t *t = &res->threads[i];
        ts_format_duration(t->elapsed_ns, buf, sizeof buf);
        report_line(rep, RPT_TABLE_ROW, "Luồng-%02d  %-9s %20llu %20llu %-4s %12s",
                    t->logical_id, thrmgr_life_name(t->life),
                    (unsigned long long)t->result_sum, (unsigned long long)t->expected_sum,
                    t->result_received && t->result_sum == t->expected_sum ? "có" : "không",
                    t->result_received ? buf : "-");
    }

    report_header(rep, "Tự kiểm tra");
    if (res->cancelled) {
        report_line(rep, RPT_WARN, "Đã hủy, kết quả chưa đầy đủ");
    } else {
        report_check(rep, res->created + res->create_failures == cfg->thread_count,
                     "Đã thử tạo đủ số luồng yêu cầu (%d thành công, %d thất bại)",
                     res->created, res->create_failures);
        report_check(rep, res->joined == res->created, "Đã thu hồi mọi luồng được tạo");
        report_check(rep, res->active_at_end == 0, "Không còn luồng hoạt động sau khi thu hồi");
        report_check(rep, res->sums_ok && res->completed == res->created,
                     "Tổng kết quả %llu bằng giá trị dự kiến %llu",
                     (unsigned long long)res->total_sum,
                     (unsigned long long)res->expected_total);
        report_check(rep, res->same_pid, "Các luồng có cùng PID %ld (cùng tiến trình)",
                     res->pid);
    }

    if (cfg->detach_demo && !res->cancelled) {
        report_header(rep, "pthread_detach()");
        if (res->detach_ran) {
            report_check(rep, res->detach_completed && res->detach_value == res->detach_expected,
                         "Luồng tách báo hoàn tất qua biến điều kiện (giá trị %llu)", (unsigned long long)res->detach_value);
            report_line(rep, RPT_NOTE, "Hệ thống tự thu hồi tài nguyên khi luồng tách kết thúc. Không thể gọi pthread_join() cho luồng này.");
            report_line(rep, RPT_NOTE, "Bộ đếm tham chiếu giữ đối tượng đồng bộ tồn tại cho tới khi cả hai bên dùng xong.");
        } else {
            report_line(rep, RPT_WARN, "Không tạo được luồng tách");
        }
    }

    if (cfg->process_demo && !res->cancelled) {
        report_header(rep, "Tiến trình và luồng");
        report_kv(rep, "Luồng ghi 999, luồng chính thấy", "%ld (không gian địa chỉ chung)",
                  res->thread_probe_after);
        report_check(rep, res->thread_probe_after == 999, "Các luồng chia sẻ bộ nhớ");
        if (res->process_supported && res->process_ran) {
            report_kv(rep, "PID tiến trình con (fork)", "%ld (PID cha %ld)", res->child_pid,
                      res->pid);
            report_kv(rep, "Tiến trình con ghi 999 và thấy", "%ld", res->process_probe_child);
            report_kv(rep, "Tiến trình cha vẫn thấy", "%ld (bản sao riêng)", res->process_probe_parent);
            report_check(rep, res->process_probe_parent == 1 && res->process_probe_child == 999,
                         "Tiến trình có không gian địa chỉ riêng sau fork().");
        } else if (!res->process_supported) {
            report_line(rep, RPT_WARN, "Máy này không hỗ trợ fork(). Có thể chạy phần minh họa tiến trình trên NetBSD/POSIX.");
        } else {
            report_line(rep, RPT_WARN, "Minh họa fork() thất bại, xem nhật ký");
        }
        report_line(rep, RPT_NOTE, "Tiến trình có không gian địa chỉ và PID riêng. Ví dụ tạo tiến trình bằng fork() và trao đổi qua đường ống.");
        report_line(rep, RPT_NOTE, "Các luồng dùng chung mã, vùng nhớ động và biến toàn cục của tiến trình. Mỗi luồng có ngăn xếp và thanh ghi riêng.");
    }
}
