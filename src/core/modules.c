/*
 * modules.c - Registry of the 14 menu entries. Every front-end (CLI
 * subcommands, CLI numbered menu, curses TUI) uses this single table, so the
 * parameters, their limits and the code that runs a demo are defined once.
 */
#include "modules.h"

#include "benchmark.h"
#include "condition_demo.h"
#include "deadlock.h"
#include "logger.h"
#include "monitor.h"
#include "mutex_demo.h"
#include "parallel_compute.h"
#include "platform.h"
#include "pool_demo.h"
#include "producer_consumer.h"
#include "race_condition.h"
#include "reader_writer.h"
#include "runtime.h"
#include "semaphore_demo.h"
#include "sysinfo.h"
#include "task_manager.h"
#include "task_shell.h"
#include "thread_manager.h"

#include <stdlib.h>

#define MOD "Modules"

/* ---------------- choice lists ---------------- */

static const char *const CH_WORKLOAD[] = { "sum", "primes", "blocks" };
static const char *const CH_SCHEDULE[] = { "static", "dynamic" };
static const char *const CH_SCENARIO[] = { "counter", "inventory", "bank" };
static const char *const CH_RACE_MODE[] = { "compare", "loadstore", "mutex", "atomic", "unsafe" };
static const char *const CH_MTX_MODE[] = { "compare", "lock", "trylock", "none" };
static const char *const CH_PC_SYNC[] = { "condvar", "semaphore" };
static const char *const CH_RW_LOCK[] = { "compare", "rwlock", "mutex" };
static const char *const CH_DL[] = { "detect", "ordering", "trylock", "timeout", "process" };
static const char *const CH_POOL_TYPE[] = { "prime", "sum", "checksum", "mixed" };
static const char *const CH_PRESET[] = { "quick", "full" };
static const char *const CH_SUITES[] = { "all", "compute", "sync", "pool", "prodcons" };
static const char *const CH_LEVEL[] = { "debug", "info", "warn", "error" };

#define P_INT(k, l, mn, mx, d, st, h)  { k, l, TS_PARAM_INT, mn, mx, d, st, NULL, 0, h }
#define P_BOOL(k, l, d, h)             { k, l, TS_PARAM_BOOL, 0, 1, d, 1, NULL, 0, h }
#define P_CHOICE(k, l, ch, d, h) \
    { k, l, TS_PARAM_CHOICE, 0, (long)TS_ARRAY_LEN(ch) - 1, d, 1, ch, (int)TS_ARRAY_LEN(ch), h }

/* ---------------- 1. thread management ---------------- */

static const ts_param_def_t P_THREADS[] = {
    P_INT("threads", "So luong thread", 1, TS_MAX_DEMO_THREADS, 8, 1, "worker threads to create"),
    P_INT("iterations", "Cong viec moi thread (n)", 1, 50000000, 2000000, 500000,
          "each thread computes id * n(n+1)/2 step by step"),
    P_INT("delay", "Do tre moi buoc (ms)", 0, 1000, 40, 10, "pacing so the TUI can show states"),
    P_BOOL("detach", "Minh hoa detached thread", 1, "also run a detached thread"),
    P_BOOL("process", "So sanh thread va process", 1, "fork() a child to compare memory sharing"),
};
static const char *const D_THREADS[] = {
    "pthread_create / pthread_join / pthread_detach, thread IDs, return values.",
    "Threads of one process share memory and the PID; a fork() child does not share memory.",
    NULL };

static int run_threads(const ts_param_values_t *v, ts_report_t *rep)
{
    thrmgr_config_t cfg = { (int)v->v[0], v->v[1], (int)v->v[2], v->v[3] != 0, v->v[4] != 0 };
    thrmgr_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = thrmgr_run(&cfg, res);
    if (rc == 0)
        thrmgr_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 2. single vs multi-thread ---------------- */

static const ts_param_def_t P_COMPUTE[] = {
    P_CHOICE("workload", "Loai cong viec", CH_WORKLOAD, 1,
             "sum: array sum, primes: prime counting, blocks: independent data blocks"),
    P_INT("size", "Kich thuoc bai toan", 1000, 50000000, 2000000, 500000,
          "elements / upper bound / number of blocks (blocks: size*block_kb <= 256 MB)"),
    P_INT("threads", "So thread", 1, TS_MAX_DEMO_THREADS, 4, 1, "threads of the parallel version"),
    P_INT("runs", "So lan chay", 1, 50, 3, 1, "measured runs of each version"),
    P_CHOICE("schedule", "Cach phan chia", CH_SCHEDULE, 1,
             "static: equal chunks, dynamic: atomic work counter"),
    P_INT("block_kb", "Kich thuoc khoi (KB)", 1, 1024, 64, 16, "only for the blocks workload"),
};
static const char *const D_COMPUTE[] = {
    "The same problem solved by one thread and by N threads; results must be identical.",
    "Reports time, speedup, efficiency and the work done by every thread.", NULL };

static int run_compute(const ts_param_values_t *v, ts_report_t *rep)
{
    pcomp_config_t cfg = { (pcomp_workload_t)v->v[0], v->v[1], (int)v->v[2], (int)v->v[3],
                           (pcomp_schedule_t)v->v[4], (int)v->v[5] };
    pcomp_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pcomp_run(&cfg, res);
    if (rc == 0)
        pcomp_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 3. race condition ---------------- */

static const ts_param_def_t P_RACE[] = {
    P_CHOICE("scenario", "Tinh huong", CH_SCENARIO, 0, "counter, inventory (overselling), bank"),
    P_CHOICE("mode", "Che do", CH_RACE_MODE, 0,
             "compare runs loadstore + mutex + atomic; unsafe = isolated UB experiment"),
    P_INT("threads", "So thread", 2, TS_MAX_DEMO_THREADS, 4, 1, "concurrent threads"),
    P_INT("iterations", "So thao tac moi thread", 1, 10000000, 100000, 10000, ""),
    P_INT("yield", "sched_yield every N ops", 0, 1000000, 64, 16,
          "widens the race window (0 = never)"),
};
static const char *const D_RACE[] = {
    "Read-modify-write split into atomic_load + atomic_store loses updates without UB.",
    "The same work with a mutex or with atomic_fetch_add is always correct.", NULL };

static int run_race(const ts_param_values_t *v, ts_report_t *rep)
{
    race_config_t cfg = { (race_scenario_t)v->v[0], (race_mode_t)v->v[1], (int)v->v[2], v->v[3],
                          (int)v->v[4] };
    race_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = race_run(&cfg, res);
    if (rc == 0)
        race_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 4. mutex ---------------- */

static const ts_param_def_t P_MUTEX[] = {
    P_INT("threads", "So thread", 1, TS_MAX_DEMO_THREADS, 6, 1, ""),
    P_INT("iterations", "So lan vao vung toi han", 1, 100000, 40, 10, ""),
    P_INT("hold_us", "Thoi gian ben trong (us)", 0, 200000, 3000, 500, "work inside the critical section"),
    P_INT("think_us", "Thoi gian ben ngoai (us)", 0, 200000, 2000, 500, "work outside"),
    P_CHOICE("mode", "Che do", CH_MTX_MODE, 0, "compare = none, lock, trylock one after another"),
};
static const char *const D_MUTEX[] = {
    "pthread_mutex_init / lock / trylock / unlock / destroy (ERRORCHECK type).",
    "Measures occupancy of the critical section: must never exceed 1 with a mutex.", NULL };

static int run_mutex(const ts_param_values_t *v, ts_report_t *rep)
{
    mtx_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                         (mtx_mode_t)v->v[4] };
    mtx_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = mtx_run(&cfg, res);
    if (rc == 0)
        mtx_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 5. semaphore ---------------- */

static const ts_param_def_t P_SEM[] = {
    P_INT("threads", "So thread", 1, TS_MAX_DEMO_THREADS, 10, 1, ""),
    P_INT("resources", "So tai nguyen", 1, TS_MAX_RESOURCES, 3, 1, "pool size"),
    P_INT("rounds", "So lan su dung moi thread", 1, 1000, 3, 1, ""),
    P_INT("hold_ms", "Thoi gian su dung (ms)", 0, 5000, 120, 10, ""),
    P_INT("think_ms", "Nghi giua cac lan (ms)", 0, 5000, 40, 10, ""),
};
static const char *const D_SEM[] = {
    "Counting semaphore guarding a pool of N identical resources (sem_wait/sem_post).",
    "At most N threads hold a resource at any time; sem_trywait shows the busy case.", NULL };

static int run_sem(const ts_param_values_t *v, ts_report_t *rep)
{
    semdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                             (int)v->v[4] };
    semdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = semdemo_run(&cfg, res);
    if (rc == 0)
        semdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 6. condition variable ---------------- */

static const ts_param_def_t P_CV[] = {
    P_INT("waiters", "So thread cho", 1, 32, 4, 1, ""),
    P_INT("signals", "So tin hieu", 1, 1000, 8, 1, "phase 1: one signal per ticket"),
    P_INT("timeout_ms", "Thoi gian cho (ms)", 10, 10000, 500, 50, "phase 3: pthread_cond_timedwait"),
    P_INT("false_wakeups", "So lan danh thuc gia", 0, 100, 3, 1,
          "phase 4: broadcasts while the predicate is false"),
    P_INT("delay", "Do tre moi buoc (ms)", 0, 1000, 80, 10, "pacing for the visualization"),
};
static const char *const D_CV[] = {
    "pthread_cond_wait / timedwait / signal / broadcast with a while-loop predicate.",
    "Shows signal vs broadcast, timeouts and why spurious wakeups are harmless.", NULL };

static int run_cv(const ts_param_values_t *v, ts_report_t *rep)
{
    cvdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                            (int)v->v[4] };
    cvdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = cvdemo_run(&cfg, res);
    if (rc == 0)
        cvdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 7. producer-consumer ---------------- */

static const ts_param_def_t P_PC[] = {
    P_INT("producers", "So producer", 1, 32, 3, 1, ""),
    P_INT("consumers", "So consumer", 1, 32, 2, 1, ""),
    P_INT("buffer", "Kich thuoc bo dem", 1, 4096, 8, 1, "capacity of the circular buffer"),
    P_INT("items", "So muc can truyen", 1, 5000000, 120, 10, ""),
    P_INT("produce_us", "Thoi gian tao (us)", 0, 1000000, 20000, 5000, ""),
    P_INT("consume_us", "Thoi gian xu ly (us)", 0, 1000000, 35000, 5000, ""),
    P_CHOICE("sync", "Dong bo", CH_PC_SYNC, 0,
             "condvar: mutex + not_full/not_empty, semaphore: empty/full counters"),
};
static const char *const D_PC[] = {
    "Bounded circular buffer: producers block when full, consumers block when empty.",
    "Every item is checked: nothing lost, nothing consumed twice.", NULL };

static int run_pc(const ts_param_values_t *v, ts_report_t *rep)
{
    pc_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], v->v[3], (int)v->v[4],
                        (int)v->v[5], (pc_sync_t)v->v[6] };
    pc_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pc_run(&cfg, res);
    if (rc == 0)
        pc_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 8. reader-writer ---------------- */

static const ts_param_def_t P_RW[] = {
    P_INT("readers", "So reader", 0, 32, 6, 1, ""),
    P_INT("writers", "So writer", 0, 16, 2, 1, ""),
    P_INT("ops", "So thao tac moi thread", 1, 100000, 25, 5, ""),
    P_INT("read_us", "Thoi gian doc (us)", 0, 1000000, 20000, 5000, ""),
    P_INT("write_us", "Thoi gian ghi (us)", 0, 1000000, 30000, 5000, ""),
    P_INT("think_us", "Thoi gian nghi (us)", 0, 1000000, 10000, 5000, ""),
    P_CHOICE("lock", "Khoa", CH_RW_LOCK, 0, "compare = rwlock then plain mutex"),
};
static const char *const D_RW[] = {
    "pthread_rwlock: many concurrent readers, writers exclusive.",
    "A data invariant is checked by every reader; no fairness claim is made.", NULL };

static int run_rw(const ts_param_values_t *v, ts_report_t *rep)
{
    rw_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3], (int)v->v[4],
                        (int)v->v[5], (rw_lock_kind_t)v->v[6] };
    rw_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = rw_run(&cfg, res);
    if (rc == 0)
        rw_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 9. deadlock ---------------- */

static const ts_param_def_t P_DL[] = {
    P_CHOICE("strategy", "Chien luoc", CH_DL, 0,
             "detect: wait-for graph, ordering, trylock+backoff, timeout, process (isolated)"),
    P_INT("threads", "So thread", 2, TS_DL_MAX_THREADS, 3, 1, ""),
    P_INT("rounds", "So vong moi thread", 1, 100, 3, 1, ""),
    P_INT("hold_ms", "Thoi gian giu khoa (ms)", 0, 2000, 100, 10, ""),
    P_INT("watchdog_ms", "Watchdog (ms)", 100, 10000, 2000, 100, "process: kill after"),
    P_INT("timeout_ms", "Gioi han cho khoa (ms)", 10, 5000, 150, 10, "timeout strategy"),
};
static const char *const D_DL[] = {
    "Circular wait between threads: detection with a wait-for graph, prevention by",
    "resource ordering, trylock+backoff and timeouts. The program never hangs.", NULL };

static int run_dl(const ts_param_values_t *v, ts_report_t *rep)
{
    dl_config_t cfg = { (dl_strategy_t)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                        (int)v->v[4], (int)v->v[5] };
    dl_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = dl_run(&cfg, res);
    if (rc == 0)
        dl_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 10. thread pool ---------------- */

static const ts_param_def_t P_POOL[] = {
    P_INT("workers", "So worker", 1, TS_POOL_MAX_WORKERS, 4, 1, ""),
    P_INT("queue", "Suc chua hang doi", 1, 4096, 16, 4, ""),
    P_INT("tasks", "So task", 1, 100000, 200, 50, ""),
    P_CHOICE("type", "Loai task", CH_POOL_TYPE, 3, ""),
    P_INT("scale", "Cong viec moi task", 1, 100, 10, 1, ""),
    P_BOOL("nonblocking", "Gui khong cho", 0, "EAGAIN + retry instead of blocking"),
};
static const char *const D_POOL[] = {
    "Fixed worker threads, bounded task queue, blocking/non-blocking submit,",
    "graceful shutdown. Every task must run exactly once with a correct result.", NULL };

static int run_pool(const ts_param_values_t *v, ts_report_t *rep)
{
    pdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (pdemo_task_type_t)v->v[3],
                           (int)v->v[4], v->v[5] != 0 };
    pdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pdemo_run(&cfg, res);
    if (rc == 0)
        pdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 11. concurrent task processing system ---------------- */

const ts_param_def_t TS_TASK_SYSTEM_PARAMS[] = {
    P_INT("workers", "So worker", 1, TS_POOL_MAX_WORKERS, 4, 1, ""),
    P_INT("queue", "Suc chua hang doi task", 1, 4096, 16, 4, ""),
    P_INT("io_limit", "So task tep dong thoi", 1, 64, 2, 1, ""),
    P_INT("max_tasks", "Suc chua danh sach task", 1, TS_TASK_ABS_MAX, TS_TASK_DEFAULT_MAX, 1024, ""),
    P_INT("demo_tasks", "So task trong demo", 1, 100000, 40, 10,
          "tasks submitted by the automatic demo and by the batch key"),
};
const int TS_TASK_SYSTEM_PARAM_COUNT = (int)TS_ARRAY_LEN(TS_TASK_SYSTEM_PARAMS);

static const char *const D_TASKS[] = {
    "Dispatcher thread -> bounded queue -> thread pool -> result store (rwlock) -> stats.",
    "Interactive: submit/list/show/cancel/stats/wait. Non-interactive run = scripted demo.",
    NULL };

static void report_out(void *ctx, const char *line)
{
    report_line((ts_report_t *)ctx, RPT_TABLE_ROW, "%s", line);
}

static int run_tasks(const ts_param_values_t *v, ts_report_t *rep)
{
    taskmgr_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (size_t)v->v[3] };
    long demo = v->v[4];
    if ((size_t)demo + 2 > cfg.max_tasks) {
        report_line(rep, RPT_BAD, "max_tasks must be at least demo_tasks + 2");
        return EINVAL;
    }
    taskmgr_t *tm = NULL;
    int rc = taskmgr_create(&tm, &cfg);
    if (rc != 0)
        return rc;
    monitor_set_status("scripted demo: %ld tasks", demo);
    report_header(rep, "Scripted session (same commands as the interactive shell)");
    char batch[48], cancel1[32], cancel2[32];
    snprintf(batch, sizeof batch, "batch %ld mixed", demo);
    /* ids are deterministic: 1..demo = batch, demo+1 = file, demo+2 = text.
     * The last batch tasks are probably still queued, so they can be
     * cancelled; if a worker already started one, cancel reports EBUSY. */
    snprintf(cancel1, sizeof cancel1, "cancel %ld", demo);
    snprintf(cancel2, sizeof cancel2, "cancel %ld", demo > 1 ? demo - 1 : demo);
    const char *script[] = { batch, "submit file data/does-not-exist.txt",
                             "submit text \"Thread safety is a property of the whole program\"",
                             cancel1, cancel2 };
    uint64_t t0 = ts_now_ns();
    for (size_t i = 0; i < TS_ARRAY_LEN(script) && !ts_cancel_requested(); i++) {
        report_line(rep, RPT_TABLE_ROW, "> %s", script[i]);
        tshell_execute(tm, script[i], report_out, rep);
    }
    taskmgr_wait_all(tm, -1);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    report_line(rep, RPT_TABLE_ROW, "> stats");
    tshell_execute(tm, "stats", report_out, rep);
    report_line(rep, RPT_TABLE_ROW, "> workers");
    tshell_execute(tm, "workers", report_out, rep);
    report_line(rep, RPT_TABLE_ROW, "> list 8");
    tshell_execute(tm, "list 8", report_out, rep);

    taskmgr_stats_t st;
    taskmgr_drain(tm);
    taskmgr_get_stats(tm, &st);
    ts_task_record_t missing;
    bool failed_found = false;
    uint64_t missing_id = st.submitted >= 2 ? st.submitted - 1 : 0; /* the bad file task */
    if (missing_id > 0 && taskmgr_get(tm, missing_id, &missing) == 0)
        failed_found = missing.status == TASK_FAILED || missing.status == TASK_CANCELLED;

    report_header(rep, "Self-checks");
    report_kv(rep, "Session time", "%.1f ms", ms);
    report_check(rep, st.submitted == st.completed + st.failed + st.cancelled,
                 "every task reached a final state (%llu = %llu + %llu + %llu)",
                 (unsigned long long)st.submitted, (unsigned long long)st.completed,
                 (unsigned long long)st.failed, (unsigned long long)st.cancelled);
    report_check(rep, st.pending + st.queued + st.running == 0, "no task left pending/running");
    report_check(rep, failed_found, "task with a missing file ended FAILED (or was cancelled), "
                                    "without crashing a worker");
    report_check(rep, st.io_max_observed <= st.io_limit,
                 "semaphore kept concurrent file tasks <= %d (max seen %d)", st.io_limit,
                 st.io_max_observed);
    report_check(rep, st.lock_order_violations == 0, "no lock-order violation (registry -> stats)");
    report_line(rep, RPT_NOTE, "Run 'threadsync tasks' (CLI) or open module 11 in the TUI for "
                               "the interactive system.");
    taskmgr_destroy(tm);
    return 0;
}

/* ---------------- 12. benchmark ---------------- */

static const ts_param_def_t P_BENCH[] = {
    P_CHOICE("preset", "Cau hinh cong viec", CH_PRESET, 0, "quick: seconds, full: larger inputs"),
    P_INT("runs", "So lan do", 1, 50, 3, 1, "plus one warm-up run"),
    P_INT("max_threads", "So thread toi da", 1, TS_MAX_DEMO_THREADS, 8, 1,
          "thread counts 1, 2, 4, ... up to this value"),
    P_CHOICE("suites", "Nhom benchmark", CH_SUITES, 0, ""),
    P_BOOL("csv", "Xuat CSV", 1, "results/benchmark_<timestamp>.csv"),
};
static const char *const D_BENCH[] = {
    "Single vs multi-thread, mutex vs atomic, pool vs thread-per-task, producer-consumer.",
    "Warm-up + repeated runs, mean/min/max/stddev, CSV export. Numbers are measured.", NULL };

static int run_bench(const ts_param_values_t *v, ts_report_t *rep)
{
    bench_config_t cfg;
    bench_default_config(&cfg, v->v[0] == 0);
    cfg.runs = (int)v->v[1];
    cfg.thread_count_n = 0;
    for (int t = 1; t <= v->v[2] && cfg.thread_count_n < TS_BENCH_MAX_THREAD_COUNTS; t *= 2)
        cfg.thread_counts[cfg.thread_count_n++] = t;
    if (cfg.thread_counts[cfg.thread_count_n - 1] != v->v[2] &&
        cfg.thread_count_n < TS_BENCH_MAX_THREAD_COUNTS)
        cfg.thread_counts[cfg.thread_count_n++] = (int)v->v[2];
    static const unsigned SUITE_BITS[] = { BENCH_SUITE_ALL, BENCH_SUITE_COMPUTE, BENCH_SUITE_SYNC,
                                           BENCH_SUITE_POOL, BENCH_SUITE_PRODCONS };
    cfg.suites = SUITE_BITS[v->v[3]];
    cfg.write_csv = v->v[4] != 0;
    bench_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    monitor_set_status("benchmark running (monitor paused while measuring)");
    int rc = bench_run(&cfg, res);
    if (rc == 0)
        bench_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 13. system information ---------------- */

static const char *const D_SYS[] = {
    "Operating system, CPUs, compiler, POSIX feature macros and live checks of",
    "the clocks, semaphores, rwlocks and timed locks used by the project.", NULL };

static int run_sysinfo(const ts_param_values_t *v, ts_report_t *rep)
{
    TS_UNUSED(v);
    sysinfo_report(rep);
    return 0;
}

/* ---------------- 14. logs ---------------- */

static const ts_param_def_t P_LOGS[] = {
    P_INT("lines", "So dong hien thi", 1, 1000, 40, 10, ""),
    P_CHOICE("level", "Muc toi thieu", CH_LEVEL, 0, ""),
};
static const char *const D_LOGS[] = {
    "Thread-safe logger: every line has time, level, logical thread and module.",
    "Shows this session's log; falls back to the tail of the log file.", NULL };

static int run_logs(const ts_param_values_t *v, ts_report_t *rep)
{
    size_t want = (size_t)v->v[0];
    ts_log_level_t min = (ts_log_level_t)v->v[1];
    ts_log_entry_t *entries = calloc(want, sizeof *entries);
    if (entries == NULL)
        return ENOMEM;
    size_t n = logger_snapshot(entries, want, min);
    report_kv(rep, "Log file", "%s", logger_file_path() ? logger_file_path() : "(none)");
    report_kv(rep, "Entries this session", "debug %llu, info %llu, warn %llu, error %llu",
              (unsigned long long)logger_total_count(TS_LOG_DEBUG),
              (unsigned long long)logger_total_count(TS_LOG_INFO),
              (unsigned long long)logger_total_count(TS_LOG_WARN),
              (unsigned long long)logger_total_count(TS_LOG_ERROR));
    /* The module run itself logs one line: hide it when it is the only one. */
    if (n > 1 || (n == 1 && strcmp(entries[0].module, MOD) != 0)) {
        report_header(rep, "Most recent entries (this session)");
        for (size_t i = 0; i < n; i++)
            report_line(rep, RPT_TABLE_ROW, "%s %-5s %-12.12s %-10.10s %s", entries[i].time_text,
                        logger_level_name(entries[i].level), entries[i].thread,
                        entries[i].module, entries[i].message);
    } else if (logger_file_path() != NULL) {
        report_header(rep, "Tail of %s", logger_file_path());
        logger_flush();
        FILE *fp = fopen(logger_file_path(), "r");
        if (fp == NULL) {
            report_line(rep, RPT_WARN, "log file not found yet");
        } else {
            /* keep the last `want` lines in a small ring of strings */
            size_t cap = want > 200 ? 200 : want, count = 0, head = 0;
            char (*ring)[TS_REPORT_TEXT_LEN] = calloc(cap, sizeof *ring);
            char line[512];
            if (ring != NULL) {
                while (fgets(line, sizeof line, fp) != NULL) {
                    line[strcspn(line, "\r\n")] = '\0';
                    ts_strlcpy(ring[(head + count) % cap], line, TS_REPORT_TEXT_LEN);
                    if (count < cap)
                        count++;
                    else
                        head = (head + 1) % cap;
                }
                for (size_t i = 0; i < count; i++)
                    report_line(rep, RPT_TABLE_ROW, "%s", ring[(head + i) % cap]);
                free(ring);
            }
            fclose(fp);
        }
    }
    free(entries);
    return 0;
}

/* ---------------- table ---------------- */

#define PARAMS(p) p, (int)TS_ARRAY_LEN(p)

static const ts_module_t MODULES[] = {
    { 1, "threads", "Thread Creation and Management", "create, join, detach, thread vs process",
      D_THREADS, TS_MODULE_GENERIC, PARAMS(P_THREADS), run_threads },
    { 2, "compute", "Single-thread vs Multi-thread", "same work, 1 vs N threads, speedup",
      D_COMPUTE, TS_MODULE_GENERIC, PARAMS(P_COMPUTE), run_compute },
    { 3, "race", "Race Condition", "lost updates, overselling, broken invariants", D_RACE,
      TS_MODULE_GENERIC, PARAMS(P_RACE), run_race },
    { 4, "mutex", "Mutex", "lock, trylock, critical section occupancy", D_MUTEX,
      TS_MODULE_GENERIC, PARAMS(P_MUTEX), run_mutex },
    { 5, "semaphore", "Semaphore", "resource pool with sem_wait / sem_post", D_SEM,
      TS_MODULE_GENERIC, PARAMS(P_SEM), run_sem },
    { 6, "condvar", "Condition Variable", "wait, timedwait, signal, broadcast", D_CV,
      TS_MODULE_GENERIC, PARAMS(P_CV), run_cv },
    { 7, "prodcons", "Producer-Consumer", "bounded circular buffer", D_PC, TS_MODULE_GENERIC,
      PARAMS(P_PC), run_pc },
    { 8, "rwlock", "Reader-Writer", "pthread_rwlock vs mutex", D_RW, TS_MODULE_GENERIC,
      PARAMS(P_RW), run_rw },
    { 9, "deadlock", "Deadlock Detection and Prevention", "wait-for graph, ordering, timeout",
      D_DL, TS_MODULE_GENERIC, PARAMS(P_DL), run_dl },
    { 10, "pool", "Thread Pool", "workers + bounded task queue", D_POOL, TS_MODULE_GENERIC,
      PARAMS(P_POOL), run_pool },
    { 11, "tasks", "Concurrent Task Processing System", "dispatcher, pool, results, stats",
      D_TASKS, TS_MODULE_TASK_SYSTEM, TS_TASK_SYSTEM_PARAMS,
      (int)TS_ARRAY_LEN(TS_TASK_SYSTEM_PARAMS), run_tasks },
    { 12, "benchmark", "Performance Benchmark", "measured runs, statistics, CSV", D_BENCH,
      TS_MODULE_GENERIC, PARAMS(P_BENCH), run_bench },
    { 13, "sysinfo", "System Information", "OS, CPU, compiler, POSIX checks", D_SYS,
      TS_MODULE_GENERIC, NULL, 0, run_sysinfo },
    { 14, "logs", "View Logs", "recent log entries", D_LOGS, TS_MODULE_LOGS, PARAMS(P_LOGS),
      run_logs },
};

const ts_module_t *modules_all(int *count)
{
    *count = (int)TS_ARRAY_LEN(MODULES);
    return MODULES;
}

const ts_module_t *modules_find(const char *name)
{
    long n;
    if (name == NULL)
        return NULL;
    if (ts_parse_long(name, 1, (long)TS_ARRAY_LEN(MODULES), &n) == 0)
        return &MODULES[n - 1];
    for (size_t i = 0; i < TS_ARRAY_LEN(MODULES); i++)
        if (ts_str_ieq(name, MODULES[i].key))
            return &MODULES[i];
    return NULL;
}

void modules_default_values(const ts_module_t *mod, ts_param_values_t *values)
{
    memset(values, 0, sizeof *values);
    for (int i = 0; i < mod->param_count && i < TS_MAX_PARAMS; i++)
        values->v[i] = mod->params[i].def;
}

int modules_param_index(const ts_module_t *mod, const char *key)
{
    for (int i = 0; i < mod->param_count; i++)
        if (ts_str_ieq(key, mod->params[i].key))
            return i;
    return -1;
}

int modules_set_value_text(const ts_module_t *mod, int index, const char *text,
                           ts_param_values_t *values, char *err, size_t errlen)
{
    const ts_param_def_t *p = &mod->params[index];
    long v;
    switch (p->kind) {
    case TS_PARAM_BOOL:
        if (ts_str_ieq(text, "1") || ts_str_ieq(text, "yes") || ts_str_ieq(text, "on") ||
            ts_str_ieq(text, "true"))
            v = 1;
        else if (ts_str_ieq(text, "0") || ts_str_ieq(text, "no") || ts_str_ieq(text, "off") ||
                 ts_str_ieq(text, "false"))
            v = 0;
        else {
            snprintf(err, errlen, "--%s expects yes/no (1/0)", p->key);
            return EINVAL;
        }
        break;
    case TS_PARAM_CHOICE:
        v = -1;
        for (int c = 0; c < p->choice_count; c++)
            if (ts_str_ieq(text, p->choices[c]))
                v = c;
        if (v < 0) {
            char list[160] = "";
            for (int c = 0; c < p->choice_count; c++) {
                strncat(list, p->choices[c], sizeof list - strlen(list) - 1);
                if (c + 1 < p->choice_count)
                    strncat(list, "|", sizeof list - strlen(list) - 1);
            }
            snprintf(err, errlen, "--%s expects one of: %s", p->key, list);
            return EINVAL;
        }
        break;
    default:
        if (ts_parse_long(text, p->min, p->max, &v) != 0) {
            snprintf(err, errlen, "--%s expects an integer in [%ld, %ld]", p->key, p->min, p->max);
            return EINVAL;
        }
        break;
    }
    values->v[index] = v;
    return 0;
}

void modules_format_value(const ts_module_t *mod, int index, const ts_param_values_t *values,
                          char *buf, size_t len)
{
    const ts_param_def_t *p = &mod->params[index];
    long v = values->v[index];
    if (p->kind == TS_PARAM_BOOL)
        snprintf(buf, len, "%s", v ? "yes" : "no");
    else if (p->kind == TS_PARAM_CHOICE && v >= 0 && v < p->choice_count)
        snprintf(buf, len, "%s", p->choices[v]);
    else
        snprintf(buf, len, "%ld", v);
}

int modules_values_from_options(const ts_module_t *mod, ts_options_t *opts,
                                ts_param_values_t *values, char *err, size_t errlen)
{
    modules_default_values(mod, values);
    for (int i = 0; i < mod->param_count; i++) {
        const char *text = options_get(opts, mod->params[i].key);
        if (text != NULL && modules_set_value_text(mod, i, text, values, err, errlen) != 0)
            return EINVAL;
    }
    return options_check_unused(opts, err, errlen);
}

int modules_execute(const ts_module_t *mod, const ts_param_values_t *values, ts_report_t *rep)
{
    char title[96];
    snprintf(title, sizeof title, "%d. %s", mod->number, mod->title);
    report_init(rep, title);
    monitor_reset(mod->title);
    ts_clear_cancel();
    LOG_INFO(MOD, "module %d (%s) started", mod->number, mod->key);
    uint64_t t0 = ts_now_ns();
    int rc = mod->run(values, rep);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    if (rc != 0) {
        char eb[96];
        ts_strerror(rc, eb, sizeof eb);
        report_line(rep, RPT_BAD, "module stopped with an error: %s (see the log)", eb);
        LOG_ERROR(MOD, "module %d (%s) failed: %s", mod->number, mod->key, eb);
        return rc;
    }
    if (ts_cancel_requested())
        report_line(rep, RPT_WARN, "run was cancelled by the user: results are partial");
    LOG_INFO(MOD, "module %d (%s) finished in %.1f ms, checks %d passed / %d failed", mod->number,
             mod->key, ms, rep->checks_passed, rep->checks_failed);
    monitor_set_status("finished in %.1f ms", ms);
    return rep->checks_failed > 0 ? 1 : 0;
}
