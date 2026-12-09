/*
 * benchmark.c - Module 12: Performance Benchmark.
 *
 * Rules followed by every suite:
 *   - inputs are generated BEFORE the timer starts;
 *   - one warm-up execution (not recorded) precedes the measured runs;
 *   - the visual monitor is disabled during the benchmark so that UI
 *     bookkeeping is not measured; the log level check is a single atomic load;
 *   - every result is verified against a sequential computation, and a row
 *     is marked verified=false if the concurrent answer differs;
 *   - mean / min / max / sample standard deviation come from measured runs.
 *
 * Nothing in this file produces a number that was not measured.
 */
#include "benchmark.h"

#include "logger.h"
#include "monitor.h"
#include "parallel_compute.h"
#include "platform.h"
#include "producer_consumer.h"
#include "runtime.h"
#include "sync_utils.h"
#include "thread_pool.h"
#include "workloads.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Benchmark"

/* ---------------- configuration ---------------- */

void bench_default_config(bench_config_t *cfg, bool quick)
{
    memset(cfg, 0, sizeof *cfg);
    static const int COUNTS[] = { 1, 2, 4, 8 };
    for (size_t i = 0; i < TS_ARRAY_LEN(COUNTS); i++)
        cfg->thread_counts[i] = COUNTS[i];
    cfg->thread_count_n = (int)TS_ARRAY_LEN(COUNTS);
    cfg->suites = BENCH_SUITE_ALL;
    cfg->warmup = 1;
    cfg->write_csv = true;
    if (quick) {
        cfg->runs = 3;
        cfg->array_size = 4000000;
        cfg->prime_limit = 300000;
        cfg->counter_ops = 1000000;
        cfg->pool_tasks = 400;
        cfg->pc_items = 100000;
    } else {
        cfg->runs = 5;
        cfg->array_size = 20000000;
        cfg->prime_limit = 2000000;
        cfg->counter_ops = 10000000;
        cfg->pool_tasks = 2000;
        cfg->pc_items = 1000000;
    }
}

int bench_validate(const bench_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->runs < 1 || cfg->runs > 50) {
        snprintf(err, errlen, "Số lần đo phải từ 1 đến 50");
        return EINVAL;
    }
    if (cfg->warmup < 0 || cfg->warmup > 5) {
        snprintf(err, errlen, "Số lần khởi động phải từ 0 đến 5");
        return EINVAL;
    }
    if (cfg->thread_count_n < 1 || cfg->thread_count_n > TS_BENCH_MAX_THREAD_COUNTS) {
        snprintf(err, errlen, "Cần từ 1 đến %d cấu hình số luồng",
                 TS_BENCH_MAX_THREAD_COUNTS);
        return EINVAL;
    }
    for (int i = 0; i < cfg->thread_count_n; i++) {
        if (cfg->thread_counts[i] < 1 || cfg->thread_counts[i] > TS_MAX_DEMO_THREADS) {
            snprintf(err, errlen, "Số luồng phải từ 1 đến %d", TS_MAX_DEMO_THREADS);
            return EINVAL;
        }
    }
    if (cfg->suites == 0 || (cfg->suites & ~(unsigned)BENCH_SUITE_ALL) != 0) {
        snprintf(err, errlen, "Nhóm phép đo không hợp lệ");
        return EINVAL;
    }
    if (cfg->array_size < 1000 || cfg->array_size > 50000000L ||
        cfg->prime_limit < 1000 || cfg->prime_limit > 50000000L) {
        snprintf(err, errlen, "Kích thước mảng và giới hạn nguyên tố phải từ 1000 đến 50000000");
        return EINVAL;
    }
    if (cfg->counter_ops < 1000 || cfg->counter_ops > 500000000L) {
        snprintf(err, errlen, "Số lượt tăng bộ đếm phải từ 1000 đến 500000000");
        return EINVAL;
    }
    if (cfg->pool_tasks < 10 || cfg->pool_tasks > 100000) {
        snprintf(err, errlen, "Số tác vụ phải từ 10 đến 100000");
        return EINVAL;
    }
    if (cfg->pc_items < 100 || cfg->pc_items > 5000000L) {
        snprintf(err, errlen, "Số phần tử trao đổi phải từ 100 đến 5000000");
        return EINVAL;
    }
    return 0;
}

int bench_parse_thread_list(const char *text, bench_config_t *cfg, char *err, size_t errlen)
{
    char buf[128];
    int n = 0;
    if (strlen(text) >= sizeof buf) {
        snprintf(err, errlen, "Danh sách số luồng quá dài");
        return EINVAL;
    }
    ts_strlcpy(buf, text, sizeof buf);
    for (char *tok = buf, *next; tok != NULL; tok = next) {
        next = strchr(tok, ',');
        if (next != NULL)
            *next++ = '\0';
        long v;
        if (n >= TS_BENCH_MAX_THREAD_COUNTS) {
            snprintf(err, errlen, "Tối đa %d cấu hình số luồng", TS_BENCH_MAX_THREAD_COUNTS);
            return EINVAL;
        }
        if (ts_parse_long(ts_trim(tok), 1, TS_MAX_DEMO_THREADS, &v) != 0) {
            snprintf(err, errlen, "Số luồng '%s' không hợp lệ (1..%d, cách nhau bằng dấu phẩy)", tok,
                     TS_MAX_DEMO_THREADS);
            return EINVAL;
        }
        cfg->thread_counts[n++] = (int)v;
    }
    cfg->thread_count_n = n;
    return 0;
}

/* ---------------- statistics helpers ---------------- */

typedef struct {
    double mean, min, max, stddev;
} stats_t;

static stats_t compute_stats(const double *v, int n)
{
    stats_t s = { 0, v[0], v[0], 0 };
    for (int i = 0; i < n; i++) {
        s.mean += v[i];
        if (v[i] < s.min) s.min = v[i];
        if (v[i] > s.max) s.max = v[i];
    }
    s.mean /= n;
    if (n > 1) {
        double acc = 0;
        for (int i = 0; i < n; i++)
            acc += (v[i] - s.mean) * (v[i] - s.mean);
        s.stddev = sqrt(acc / (n - 1)); /* sample standard deviation */
    }
    return s;
}

static bench_row_t *new_row(bench_result_t *res, const char *suite, const char *variant,
                            int threads, const char *workload)
{
    if (res->count >= TS_BENCH_MAX_ROWS)
        return NULL;
    bench_row_t *r = &res->rows[res->count++];
    memset(r, 0, sizeof *r);
    ts_strlcpy(r->suite, suite, sizeof r->suite);
    ts_strlcpy(r->variant, variant, sizeof r->variant);
    ts_strlcpy(r->workload, workload, sizeof r->workload);
    r->threads = threads;
    return r;
}

static void fill_timing(bench_row_t *r, const double *ms, int n)
{
    stats_t s = compute_stats(ms, n);
    r->runs = n;
    r->mean_ms = s.mean;
    r->min_ms = s.min;
    r->max_ms = s.max;
    r->stddev_ms = s.stddev;
}

static bool stop_requested(bench_result_t *res)
{
    if (ts_cancel_requested() || runtime_interrupted()) {
        res->cancelled = true;
        return true;
    }
    return false;
}

/* ---------------- suite 1: compute (single vs multi-thread) ---------------- */

static int suite_compute(const bench_config_t *cfg, bench_result_t *res, pcomp_workload_t wl,
                         long size, pcomp_schedule_t sched)
{
    pcomp_data_t *data = NULL;
    double ms[50];
    char workload[48];
    int rc = pcomp_prepare(wl, size, 64, &data); /* input generated outside timing */
    if (rc != 0)
        return rc;
    snprintf(workload, sizeof workload, "%s n=%ld", pcomp_workload_name(wl), size);
    uint64_t units = pcomp_work_units(data);

    /* Baseline: threads == 0 runs inline, no pthread_create at all. */
    uint64_t expected = 0, value = 0, ns = 0;
    double baseline_ms = 0;
    for (int w = 0; w < cfg->warmup; w++)
        pcomp_execute(data, 0, sched, &expected, &ns, NULL, NULL);
    for (int r = 0; r < cfg->runs && !stop_requested(res); r++) {
        pcomp_execute(data, 0, sched, &expected, &ns, NULL, NULL);
        ms[r] = ts_ns_to_ms(ns);
    }
    if (res->cancelled)
        goto out;
    bench_row_t *row = new_row(res, "compute", "single", 1, workload);
    if (row != NULL) {
        fill_timing(row, ms, cfg->runs);
        baseline_ms = row->mean_ms;
        row->throughput = row->mean_ms > 0 ? (double)units / row->mean_ms / 1000.0 : 0;
        ts_strlcpy(row->throughput_unit, "Mitem/s", sizeof row->throughput_unit);
        row->speedup = 1.0;
        row->efficiency = 1.0;
        row->completed = units;
        row->verified = true;
    }
    LOG_INFO(MOD, "%s đơn luồng %.3f ms (kết quả %llu)", workload, baseline_ms,
             (unsigned long long)expected);

    for (int i = 0; i < cfg->thread_count_n && !stop_requested(res); i++) {
        int t = cfg->thread_counts[i];
        bool verified = true;
        for (int w = 0; w < cfg->warmup; w++)
            pcomp_execute(data, t, sched, &value, &ns, NULL, NULL);
        int done = 0;
        for (int r = 0; r < cfg->runs && !stop_requested(res); r++) {
            rc = pcomp_execute(data, t, sched, &value, &ns, NULL, NULL);
            if (rc != 0)
                goto out;
            ms[done++] = ts_ns_to_ms(ns);
            if (value != expected)
                verified = false;
        }
        if (done == 0)
            break;
        row = new_row(res, "compute", sched == PCOMP_DYNAMIC ? "multi-dynamic" : "multi-static",
                      t, workload);
        if (row == NULL)
            break;
        fill_timing(row, ms, done);
        row->throughput = row->mean_ms > 0 ? (double)units / row->mean_ms / 1000.0 : 0;
        ts_strlcpy(row->throughput_unit, "Mitem/s", sizeof row->throughput_unit);
        row->speedup = verified && row->mean_ms > 0 ? baseline_ms / row->mean_ms : 0;
        row->efficiency = row->speedup / t;
        row->completed = units;
        row->verified = verified;
        LOG_INFO(MOD, "%s %d luồng: trung bình %.3f ms, tăng tốc %.2f%s", workload, t, row->mean_ms,
                 row->speedup, verified ? "" : " (KẾT QUẢ LỆCH)");
    }
out:
    pcomp_free(data);
    return rc;
}

/* ---------------- suite 2: counter synchronization ---------------- */

typedef enum { CNT_PLAIN_SINGLE, CNT_MUTEX, CNT_ATOMIC } counter_mode_t;

typedef struct {
    counter_mode_t   mode;
    long             ops;
    pthread_mutex_t *lock;
    long            *counter;     /* protected by lock         */
    atomic_long     *acounter;    /* lock-free variant         */
    ts_gate_t       *gate;
    uint64_t         contention;  /* trylock found the lock busy */
} counter_arg_t;

static void *counter_worker(void *p)
{
    counter_arg_t *a = p;
    ts_gate_wait(a->gate);
    if (a->mode == CNT_MUTEX) {
        for (long i = 0; i < a->ops; i++) {
            /* trylock first only to COUNT contention; correctness comes from
             * the lock that is always held around the increment. */
            if (pthread_mutex_trylock(a->lock) != 0) {
                a->contention++;
                ts_lock(a->lock);
            }
            (*a->counter)++;
            ts_unlock(a->lock);
        }
    } else {
        for (long i = 0; i < a->ops; i++)
            atomic_fetch_add_explicit(a->acounter, 1, memory_order_relaxed);
    }
    return NULL;
}

/* One timed execution: threads are created first and released together by
 * a gate, so thread creation is outside the measured interval. */
static int counter_once(counter_mode_t mode, int threads, long total_ops, double *ms_out,
                        uint64_t *contention_out, bool *ok_out)
{
    pthread_mutex_t lock;
    long counter = 0;
    atomic_long acounter;
    ts_gate_t gate;
    pthread_t tids[TS_MAX_DEMO_THREADS];
    counter_arg_t args[TS_MAX_DEMO_THREADS];
    int created = 0, rc = 0;

    atomic_init(&acounter, 0);
    if (mode == CNT_PLAIN_SINGLE) {
        volatile long plain = 0; /* volatile: keep the loop from being folded away */
        uint64_t t0 = ts_now_ns();
        for (long i = 0; i < total_ops; i++)
            plain = plain + 1;
        *ms_out = ts_ns_to_ms(ts_now_ns() - t0);
        *contention_out = 0;
        *ok_out = plain == total_ops;
        return 0;
    }
    TS_PT_CHECK(pthread_mutex_init(&lock, NULL));
    if ((rc = ts_gate_init(&gate)) != 0) {
        pthread_mutex_destroy(&lock);
        return rc;
    }
    for (int i = 0; i < threads; i++) {
        args[i] = (counter_arg_t){ mode, total_ops / threads + (i < total_ops % threads ? 1 : 0),
                                   &lock, &counter, &acounter, &gate, 0 };
        if ((rc = pthread_create(&tids[i], NULL, counter_worker, &args[i])) != 0)
            break;
        created++;
    }
    uint64_t t0 = ts_now_ns();
    ts_gate_open(&gate); /* release everybody (also on partial creation) */
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    uint64_t t1 = ts_now_ns();
    long expected = 0;
    uint64_t contention = 0;
    for (int i = 0; i < created; i++) {
        expected += args[i].ops;
        contention += args[i].contention;
    }
    long got = mode == CNT_MUTEX ? counter : atomic_load(&acounter);
    *ms_out = ts_ns_to_ms(t1 - t0);
    *contention_out = contention;
    *ok_out = rc == 0 && got == expected && expected == total_ops;
    ts_gate_destroy(&gate);
    TS_PT_CHECK(pthread_mutex_destroy(&lock));
    return rc;
}

static int suite_sync(const bench_config_t *cfg, bench_result_t *res)
{
    char workload[48];
    double ms[50];
    snprintf(workload, sizeof workload, "%ld thao tác đếm", cfg->counter_ops);
    double baseline_ms = 0;

    struct {
        counter_mode_t mode;
        const char    *name;
    } variants[] = { { CNT_PLAIN_SINGLE, "single-plain" }, { CNT_MUTEX, "mutex" },
                     { CNT_ATOMIC, "atomic" } };
    for (size_t v = 0; v < TS_ARRAY_LEN(variants) && !stop_requested(res); v++) {
        int nt = variants[v].mode == CNT_PLAIN_SINGLE ? 1 : cfg->thread_count_n;
        for (int i = 0; i < nt && !stop_requested(res); i++) {
            int t = variants[v].mode == CNT_PLAIN_SINGLE ? 1 : cfg->thread_counts[i];
            uint64_t cont = 0, cont_total = 0;
            bool ok = true, run_ok;
            double tmp;
            for (int w = 0; w < cfg->warmup; w++)
                counter_once(variants[v].mode, t, cfg->counter_ops, &tmp, &cont, &run_ok);
            int done = 0;
            for (int r = 0; r < cfg->runs && !stop_requested(res); r++) {
                int rc = counter_once(variants[v].mode, t, cfg->counter_ops, &ms[done], &cont, &run_ok);
                if (rc != 0)
                    return rc;
                done++;
                cont_total += cont;
                ok = ok && run_ok;
            }
            if (done == 0)
                break;
            bench_row_t *row = new_row(res, "sync", variants[v].name, t, workload);
            if (row == NULL)
                return ENOSPC;
            fill_timing(row, ms, done);
            if (variants[v].mode == CNT_PLAIN_SINGLE)
                baseline_ms = row->mean_ms;
            row->throughput =
                row->mean_ms > 0 ? (double)cfg->counter_ops / row->mean_ms / 1000.0 : 0;
            ts_strlcpy(row->throughput_unit, "Mops/s", sizeof row->throughput_unit);
            row->speedup = ok && row->mean_ms > 0 && baseline_ms > 0 ? baseline_ms / row->mean_ms : 0;
            row->efficiency = row->speedup / t;
            row->completed = (uint64_t)cfg->counter_ops;
            row->contention = done > 0 ? cont_total / (uint64_t)done : 0;
            row->verified = ok;
        }
    }
    return 0;
}

/* ---------------- suite 3: thread pool vs thread-per-task ---------------- */

typedef struct {
    uint64_t lo, hi;
    uint64_t result;
} small_task_t;

static int pool_small_task(void *arg, uint64_t tag, const ts_worker_info_t *w)
{
    small_task_t *t = arg;
    TS_UNUSED(tag);
    TS_UNUSED(w);
    t->result = ts_count_primes(t->lo, t->hi);
    return 0;
}

static void *per_task_thread(void *arg)
{
    small_task_t *t = arg;
    t->result = ts_count_primes(t->lo, t->hi);
    return NULL;
}

static void prepare_small_tasks(small_task_t *tasks, long n)
{
    for (long i = 0; i < n; i++) {
        tasks[i].lo = (uint64_t)i * 2000U + 1;
        tasks[i].hi = tasks[i].lo + 1500;
        tasks[i].result = 0;
    }
}

static uint64_t sum_small(const small_task_t *tasks, long n)
{
    uint64_t s = 0;
    for (long i = 0; i < n; i++)
        s += tasks[i].result;
    return s;
}

/* Thread-per-task: one pthread_create + pthread_join per task, at most
 * `threads` alive at the same time (waves). */
static int run_thread_per_task(small_task_t *tasks, long n, int threads, double *ms)
{
    pthread_t tids[TS_MAX_DEMO_THREADS];
    uint64_t t0 = ts_now_ns();
    for (long base = 0; base < n; base += threads) {
        int wave = (int)TS_MIN((long)threads, n - base);
        int created = 0, rc = 0;
        for (int i = 0; i < wave; i++) {
            if ((rc = pthread_create(&tids[i], NULL, per_task_thread, &tasks[base + i])) != 0)
                break;
            created++;
        }
        for (int i = 0; i < created; i++)
            TS_PT_CHECK(pthread_join(tids[i], NULL));
        if (rc != 0)
            return rc;
    }
    *ms = ts_ns_to_ms(ts_now_ns() - t0);
    return 0;
}

/* Thread pool: the whole life of the pool is measured (creation, submit,
 * wait, shutdown) so the comparison with thread-per-task is fair. */
static int run_pool(small_task_t *tasks, long n, int threads, double *ms, double *wait_us)
{
    ts_thread_pool_t *pool = NULL;
    ts_pool_config_t pcfg = { threads, 64, "BenchW", NULL, NULL };
    uint64_t t0 = ts_now_ns();
    int rc = pool_create(&pool, &pcfg);
    if (rc != 0)
        return rc;
    for (long i = 0; i < n && rc == 0; i++)
        rc = pool_submit(pool, pool_small_task, &tasks[i], (uint64_t)i + 1, true);
    pool_wait_idle(pool, -1);
    ts_pool_snapshot_t snap;
    pool_snapshot(pool, &snap);
    pool_shutdown(pool, POOL_SHUTDOWN_GRACEFUL);
    *ms = ts_ns_to_ms(ts_now_ns() - t0);
    pool_destroy(pool);
    uint64_t fin = snap.completed + snap.failed;
    *wait_us = fin ? (double)snap.wait_ns_total / (double)fin / 1000.0 : 0;
    return rc;
}

static int suite_pool(const bench_config_t *cfg, bench_result_t *res)
{
    long n = cfg->pool_tasks;
    small_task_t *tasks = calloc((size_t)n, sizeof *tasks);
    if (tasks == NULL)
        return ENOMEM;
    char workload[48];
    snprintf(workload, sizeof workload, "%ld tác vụ đếm số nguyên tố", n);
    prepare_small_tasks(tasks, n);
    for (long i = 0; i < n; i++) /* sequential reference */
        tasks[i].result = ts_count_primes(tasks[i].lo, tasks[i].hi);
    uint64_t expected = sum_small(tasks, n);

    for (int variant = 0; variant < 2 && !stop_requested(res); variant++) {
        for (int i = 0; i < cfg->thread_count_n && !stop_requested(res); i++) {
            int t = cfg->thread_counts[i];
            double ms[50], tmp, wait_us = 0, wait_sum = 0;
            bool ok = true;
            for (int w = 0; w < cfg->warmup; w++) {
                prepare_small_tasks(tasks, n);
                if (variant == 0)
                    run_thread_per_task(tasks, n, t, &tmp);
                else
                    run_pool(tasks, n, t, &tmp, &wait_us);
            }
            int done = 0;
            for (int r = 0; r < cfg->runs && !stop_requested(res); r++) {
                prepare_small_tasks(tasks, n); /* reset results: outside timing */
                int rc = variant == 0 ? run_thread_per_task(tasks, n, t, &ms[done])
                                      : run_pool(tasks, n, t, &ms[done], &wait_us);
                if (rc != 0) {
                    free(tasks);
                    return rc;
                }
                wait_sum += wait_us;
                done++;
                if (sum_small(tasks, n) != expected)
                    ok = false;
            }
            if (done == 0)
                continue;
            bench_row_t *row =
                new_row(res, "pool", variant == 0 ? "thread-per-task" : "thread-pool", t, workload);
            if (row == NULL)
                break;
            fill_timing(row, ms, done);
            row->throughput = row->mean_ms > 0 ? (double)n * 1000.0 / row->mean_ms : 0;
            ts_strlcpy(row->throughput_unit, "task/s", sizeof row->throughput_unit);
            row->completed = (uint64_t)n;
            row->avg_wait_us = variant == 1 ? wait_sum / done : 0;
            row->verified = ok;
        }
    }
    /* speedup of the pool relative to thread-per-task with the same threads */
    for (int i = 0; i < res->count; i++) {
        bench_row_t *p = &res->rows[i];
        if (strcmp(p->suite, "pool") != 0 || strcmp(p->variant, "thread-pool") != 0)
            continue;
        for (int j = 0; j < res->count; j++) {
            bench_row_t *q = &res->rows[j];
            if (strcmp(q->suite, "pool") == 0 && strcmp(q->variant, "thread-per-task") == 0 &&
                p->verified && q->verified && q->threads == p->threads && p->mean_ms > 0) {
                p->speedup = q->mean_ms / p->mean_ms;
                q->speedup = 1.0;
            }
        }
    }
    free(tasks);
    return 0;
}

/* ---------------- suite 4: producer-consumer throughput ---------------- */

static int suite_prodcons(const bench_config_t *cfg, bench_result_t *res)
{
    char workload[48];
    snprintf(workload, sizeof workload, "%ld phần tử, bộ đệm 64", cfg->pc_items);
    for (int s = 0; s < 2 && !stop_requested(res); s++) {
        for (int i = 0; i < cfg->thread_count_n && !stop_requested(res); i++) {
            int t = cfg->thread_counts[i];
            if (t < 2)
                continue; /* needs at least one producer and one consumer */
            pc_config_t pc = { t / 2, t - t / 2, 64, cfg->pc_items, 0, 0, (pc_sync_t)s };
            if (pc.producers > 32 || pc.consumers > 32)
                continue;
            pc_result_t pr;
            double ms[50];
            bool ok = true;
            uint64_t waits = 0;
            for (int w = 0; w < cfg->warmup; w++)
                pc_run(&pc, &pr);
            int done = 0;
            for (int r = 0; r < cfg->runs && !stop_requested(res); r++) {
                int rc = pc_run(&pc, &pr);
                if (rc != 0)
                    return rc;
                if (pr.cancelled) {
                    ok = false;
                    break;
                }
                ms[done++] = ts_ns_to_ms(pr.elapsed_ns);
                waits += (uint64_t)(pr.producer_waits + pr.consumer_waits);
                ok = ok && pr.ok;
            }
            if (done == 0)
                continue;
            char variant[20];
            snprintf(variant, sizeof variant, "%s %dP/%dC", s == 0 ? "condvar" : "semaphore",
                     pc.producers, pc.consumers);
            bench_row_t *row = new_row(res, "prodcons", variant, t, workload);
            if (row == NULL)
                return ENOSPC;
            fill_timing(row, ms, done);
            row->throughput =
                row->mean_ms > 0 ? (double)cfg->pc_items / row->mean_ms / 1000.0 : 0;
            ts_strlcpy(row->throughput_unit, "Mitem/s", sizeof row->throughput_unit);
            row->completed = (uint64_t)cfg->pc_items;
            row->contention = waits / (uint64_t)done;
            row->verified = ok;
        }
    }
    return 0;
}

/* ---------------- driver ---------------- */

int bench_run(const bench_config_t *cfg, bench_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (bench_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->cpu_count = ts_cpu_count();
    bool monitor_was = monitor_is_enabled();
    monitor_set_enabled(false); /* no UI bookkeeping inside timed regions */
    uint64_t t0 = ts_now_ns();
    LOG_INFO(MOD, "Bắt đầu đo: %d lần đo + %d lần khởi động, %d cấu hình số luồng, mã nhóm 0x%x",
             cfg->runs, cfg->warmup, cfg->thread_count_n, cfg->suites);

    int rc = 0;
    if (rc == 0 && (cfg->suites & BENCH_SUITE_COMPUTE) && !stop_requested(res)) {
        rc = suite_compute(cfg, res, PCOMP_ARRAY_SUM, cfg->array_size, PCOMP_STATIC);
        if (rc == 0 && !stop_requested(res))
            rc = suite_compute(cfg, res, PCOMP_PRIME_COUNT, cfg->prime_limit, PCOMP_DYNAMIC);
    }
    if (rc == 0 && (cfg->suites & BENCH_SUITE_SYNC) && !stop_requested(res))
        rc = suite_sync(cfg, res);
    if (rc == 0 && (cfg->suites & BENCH_SUITE_POOL) && !stop_requested(res))
        rc = suite_pool(cfg, res);
    if (rc == 0 && (cfg->suites & BENCH_SUITE_PRODCONS) && !stop_requested(res))
        rc = suite_prodcons(cfg, res);

    res->total_ns = ts_now_ns() - t0;
    monitor_set_enabled(monitor_was);
    if (rc != 0)
        return rc;
    if (res->cancelled)
        LOG_WARN(MOD, "Đã hủy phép đo, chỉ có kết quả một phần");

    if (cfg->write_csv && res->count > 0) {
        if (cfg->csv_path[0] != '\0') {
            ts_strlcpy(res->csv_path, cfg->csv_path, sizeof res->csv_path);
        } else {
            char stamp[32];
            ts_ensure_dir(TS_RESULTS_DIR);
            ts_timestamp_for_file(stamp, sizeof stamp);
            snprintf(res->csv_path, sizeof res->csv_path, "%s/benchmark_%s.csv", TS_RESULTS_DIR,
                     stamp);
        }
        res->csv_written = bench_write_csv(res, res->csv_path) == 0;
    }
    LOG_INFO(MOD, "Đã đo %d dòng kết quả trong %.1f s", res->count,
             (double)res->total_ns / 1e9);
    return 0;
}

int bench_write_csv(const bench_result_t *res, const char *path)
{
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        char eb[96];
        ts_strerror(errno, eb, sizeof eb);
        LOG_ERROR(MOD, "Không ghi được %s: %s", path, eb);
        return errno ? errno : EIO;
    }
    fprintf(fp, "suite,variant,threads,workload,runs,mean_ms,min_ms,max_ms,stddev_ms,"
                "throughput,throughput_unit,speedup,efficiency,completed,failed,avg_wait_us,"
                "contention,verified,cpu_count\n");
    for (int i = 0; i < res->count; i++) {
        const bench_row_t *r = &res->rows[i];
        fprintf(fp, "%s,%s,%d,\"%s\",%d,%.4f,%.4f,%.4f,%.4f,%.3f,%s,%.3f,%.3f,%llu,%llu,%.3f,%llu,"
                    "%s,%d\n",
                r->suite, r->variant, r->threads, r->workload, r->runs, r->mean_ms, r->min_ms,
                r->max_ms, r->stddev_ms, r->throughput, r->throughput_unit, r->speedup,
                r->efficiency, (unsigned long long)r->completed, (unsigned long long)r->failed,
                r->avg_wait_us, (unsigned long long)r->contention, r->verified ? "yes" : "no",
                res->cpu_count);
    }
    int rc = ferror(fp) ? EIO : 0;
    if (fclose(fp) != 0)
        rc = EIO;
    if (rc == 0)
        LOG_INFO(MOD, "Đã ghi CSV: %s", path);
    return rc;
}

/* CSV identifiers remain stable, while the on-screen table uses Vietnamese. */
static const char *bench_label(const char *key)
{
    static const struct { const char *key, *label; } labels[] = {
        { "compute", "Tính toán" }, { "sync", "Đồng bộ" }, { "pool", "Nhóm luồng" },
        { "prodcons", "Tạo/nhận" }, { "single", "Đơn luồng" }, { "atomic", "Nguyên tử" },
        { "multi-static", "Chia trước" }, { "multi-dynamic", "Cấp việc động" },
        { "single-plain", "Đơn luồng không khóa" }, { "thread-per-task", "Tạo luồng mỗi lần" },
        { "thread-pool", "Dùng lại luồng" }, { "Mitem/s", "triệu mục/s" },
        { "Mops/s", "triệu lượt/s" }, { "task/s", "tác vụ/s" }
    };
    for (size_t i = 0; i < TS_ARRAY_LEN(labels); ++i)
        if (strcmp(key, labels[i].key) == 0)
            return labels[i].label;
    return key;
}

void bench_report(const bench_config_t *cfg, const bench_result_t *res, ts_report_t *rep)
{
    char counts[64] = "";
    for (int i = 0; i < cfg->thread_count_n; i++) {
        char one[8];
        snprintf(one, sizeof one, "%s%d", i ? "," : "", cfg->thread_counts[i]);
        strncat(counts, one, sizeof counts - strlen(counts) - 1);
    }
    report_header(rep, "Cấu hình");
    report_kv(rep, "Số CPU theo sysconf", "%d", res->cpu_count);
    report_kv(rep, "Số lần chạy mỗi cấu hình", "%d lần đo + %d lần khởi động", cfg->runs, cfg->warmup);
    report_kv(rep, "Các mức số luồng", "%s", counts);
    report_kv(rep, "Kích thước dữ liệu", "Mảng %ld phần tử, số nguyên tố <= %ld, bộ đếm %ld", cfg->array_size,
              cfg->prime_limit, cfg->counter_ops);
    report_kv(rep, "", "Nhóm luồng %ld tác vụ, bên tạo/nhận %ld phần tử", cfg->pool_tasks, cfg->pc_items);
    report_kv(rep, "Tổng thời gian đo", "%.2f s", (double)res->total_ns / 1e9);
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Đã hủy phép đo, bảng chỉ chứa các kết quả đã thu được");

    report_header(rep, "Kết quả (thời gian trung bình)");
    report_line(rep, RPT_TABLE_HEAD, "%-8s %-17s %3s %10s %8s %11s %-7s %6s %5s %s", "NHÓM",
                "BIẾN THỂ", "LUỒNG", "TB ms", "ĐLC ms", "THÔNG LƯỢNG", "ĐƠN VỊ", "TĂNG TỐC", "HIỆU SUẤT",
                "OK");
    int unverified = 0;
    const char *last_suite = "", *last_workload = "";
    for (int i = 0; i < res->count; i++) {
        const bench_row_t *r = &res->rows[i];
        char sp[16] = "-", eff[16] = "-";
        if (r->speedup > 0)
            snprintf(sp, sizeof sp, "%.2fx", r->speedup);
        if (r->efficiency > 0)
            snprintf(eff, sizeof eff, "%.0f%%", r->efficiency * 100.0);
        if (strcmp(last_suite, r->suite) != 0 || strcmp(last_workload, r->workload) != 0) {
            if (i > 0)
                report_line(rep, RPT_TABLE_ROW, "%s", "");
            report_line(rep, RPT_NOTE, "%s: %s", bench_label(r->suite), r->workload);
        }
        last_suite = r->suite;
        last_workload = r->workload;
        report_line(rep, RPT_TABLE_ROW, "%-8s %-17s %3d %10.3f %8.3f %11.2f %-7s %6s %5s %s",
                    bench_label(r->suite), bench_label(r->variant), r->threads, r->mean_ms,
                    r->stddev_ms, r->throughput, bench_label(r->throughput_unit),
                    sp, eff, r->verified ? "đạt" : "lỗi");
        if (!r->verified)
            unverified++;
    }

    report_header(rep, "Tự kiểm tra");
    report_check(rep, unverified == 0, "Mọi kết quả đồng thời khớp kết quả tuần tự (%d sai khác)", unverified);
    if (cfg->write_csv) {
        if (res->csv_written)
            report_check(rep, true, "Đã xuất CSV vào %s", res->csv_path);
        else
            report_check(rep, false, "Xuất CSV thất bại (%s)",
                         res->csv_path[0] ? res->csv_path : "bảng rỗng");
    }

    report_header(rep, "Cách đọc kết quả");
    report_line(rep, RPT_NOTE, "Tính toán: hệ số tăng tốc bằng thời gian trung bình đơn luồng chia cho đa luồng. Hiệu suất bằng hệ số tăng tốc chia số luồng.");
    report_line(rep, RPT_NOTE, "Đồng bộ: mốc so sánh là vòng lặp đơn luồng không khóa. Hệ số dưới 1 phản ánh chi phí đồng bộ.");
    report_line(rep, RPT_NOTE, "Nhóm luồng: chia thời gian tạo luồng riêng cho từng tác vụ cho thời gian dùng nhóm luồng, với cùng số luồng.");
    report_line(rep, RPT_NOTE, "Khi số luồng vượt số lõi (%d), CPU không thể thực hiện thêm luồng song song. Kết quả còn phụ thuộc tải hệ thống.", res->cpu_count);
}
