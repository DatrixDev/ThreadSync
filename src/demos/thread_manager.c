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

#define MOD "Threads"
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

static const char *const LIFE_NAMES[] = { "NEW", "RUNNING", "FINISHED", "JOINED", "FAILED" };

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
        snprintf(err, errlen, "thread count must be in [1, %d]", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->iterations < 1 || cfg->iterations > 50000000L) {
        snprintf(err, errlen, "iterations must be in [1, 50000000]");
        return EINVAL;
    }
    if (cfg->step_delay_ms < 0 || cfg->step_delay_ms > 1000) {
        snprintf(err, errlen, "step delay must be in [0, 1000] ms");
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
    logger_set_thread_name("Thread-%02d", a->logical_id);

    int now_active = atomic_fetch_add(a->active, 1) + 1;
    ts_atomic_max_int(a->peak, now_active);
    monitor_set_state(a->monitor_id, TS_THREAD_RUNNING, "started, computing 0%%");
    LOG_DEBUG(MOD, "started with argument {id=%d, iterations=%ld}", a->logical_id,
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
            monitor_set_state(a->monitor_id, TS_THREAD_SLEEPING, "step %d/%d done, pacing",
                              step + 1, WORK_STEPS);
            if (!ts_pause_ms((uint64_t)a->step_delay_ms)) {
                cancelled = true;
                break;
            }
        }
        monitor_set_state(a->monitor_id, TS_THREAD_RUNNING, "computing %d%%",
                          (step + 1) * 100 / WORK_STEPS);
    }

    worker_result_t *r = malloc(sizeof *r);
    if (r != NULL) {
        r->sum = sum;
        r->elapsed_ns = ts_now_ns() - t0;
        r->pid = ts_process_id();
        r->cancelled = cancelled;
    }
    monitor_set_state(a->monitor_id, TS_THREAD_FINISHED, "returned sum=%llu",
                      (unsigned long long)sum);
    LOG_DEBUG(MOD, "finished, returning result %llu", (unsigned long long)sum);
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
    logger_set_thread_name("Detached");
    monitor_set_state(l->monitor_id, TS_THREAD_RUNNING, "detached: computing");
    uint64_t sum = 0;
    for (long k = 1; k <= l->n; k++)
        sum += (uint64_t)k;
    monitor_set_state(l->monitor_id, TS_THREAD_FINISHED, "detached: done, signalling");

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
        LOG_ERROR(MOD, "detach demo: out of memory");
        return;
    }
    bool mutex_ready = pthread_mutex_init(&l->lock, NULL) == 0;
    if (!mutex_ready || pthread_cond_init(&l->done_cv, NULL) != 0) {
        if (mutex_ready)
            pthread_mutex_destroy(&l->lock);
        LOG_ERROR(MOD, "detach demo: cannot initialise latch");
        free(l);
        return;
    }
    l->n = 1000000;
    l->monitor_id = monitor_register("detached", "Detached");
    atomic_init(&l->refs, 2);
    res->detach_expected = (uint64_t)l->n * (uint64_t)(l->n + 1) / 2;

    pthread_t tid;
    int rc = pthread_create(&tid, NULL, detached_main, l);
    if (rc != 0) {
        LOG_ERROR(MOD, "detach demo: pthread_create failed (%d)", rc);
        atomic_store(&l->refs, 1);
        latch_release(l);
        return;
    }
    res->detach_ran = true;
    rc = pthread_detach(tid);
    if (rc != 0) {
        LOG_ERROR(MOD, "pthread_detach failed (%d)", rc);
        TS_PT_CHECK(pthread_join(tid, NULL));
        res->detach_ran = false;
    } else
        LOG_INFO(MOD, "thread detached: it will clean up after itself, no pthread_join");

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
            TS_FATAL("pthread_cond_timedwait failed: %d", wrc);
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
        LOG_ERROR(MOD, "pipe failed: errno %d", errno);
        return;
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        LOG_ERROR(MOD, "fork failed: errno %d", errno);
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
    LOG_INFO(MOD, "fork(): child pid %ld wrote 999 into its copy, parent still sees %ld",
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
    monitor_set_status("creating %d threads with pthread_create()", n);
    LOG_INFO(MOD, "process %ld creates %d threads", res->pid, n);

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
        args[i].monitor_id = monitor_register("thread", "Thread-%02d", i + 1);
        int rc = pthread_create(&tids[i], NULL, worker_main, &args[i]);
        if (rc != 0) {
            info->life = THR_LIFE_FAILED;
            res->create_failures++;
            monitor_set_state(args[i].monitor_id, TS_THREAD_ABORTED, "pthread_create error %d", rc);
            LOG_WARN(MOD, "pthread_create failed for Thread-%02d (error %d)", i + 1, rc);
            continue;
        }
        started[i] = true;
        info->life = THR_LIFE_RUNNING;
        res->created++;
    }
    LOG_INFO(MOD, "%d threads created, %d failures; joining", res->created, res->create_failures);
    monitor_set_status("waiting for threads with pthread_join()");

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
        monitor_set_status("pthread_detach() demonstration");
        run_detach_demo(res);
    }
    if (!res->cancelled && cfg->process_demo) {
        monitor_set_status("process vs thread demonstration");
        run_process_demo(res);
    }
    monitor_set_status("finished");
    LOG_INFO(MOD, "created=%d joined=%d completed=%d peak active=%d", res->created, res->joined,
             res->completed, res->peak_active);
    return 0;
}

void thrmgr_report(const thrmgr_config_t *cfg, const thrmgr_result_t *res, ts_report_t *rep)
{
    char buf[64];
    report_header(rep, "Configuration");
    report_kv(rep, "Threads requested", "%d", cfg->thread_count);
    report_kv(rep, "Iterations per thread", "%ld", cfg->iterations);
    report_kv(rep, "Work of thread i", "sum_{k=1..n} k*i = i*n(n+1)/2");

    report_header(rep, "Thread statistics");
    report_kv(rep, "Created (pthread_create)", "%d", res->created);
    report_kv(rep, "Creation failures", "%d", res->create_failures);
    report_kv(rep, "Joined (pthread_join)", "%d", res->joined);
    report_kv(rep, "Completed with result", "%d", res->completed);
    report_kv(rep, "Peak simultaneously active", "%d", res->peak_active);
    report_kv(rep, "Active at the end", "%d", res->active_at_end);
    ts_format_duration(res->total_ns, buf, sizeof buf);
    report_kv(rep, "Total time (create..join)", "%s", buf);

    report_header(rep, "Per-thread results (returned through pthread_join)");
    report_line(rep, RPT_TABLE_HEAD, "%-10s %-9s %20s %20s %-4s %12s", "THREAD", "STATE",
                "RESULT", "EXPECTED", "OK", "TIME");
    for (int i = 0; i < res->thread_count; i++) {
        const thrmgr_thread_info_t *t = &res->threads[i];
        ts_format_duration(t->elapsed_ns, buf, sizeof buf);
        report_line(rep, RPT_TABLE_ROW, "Thread-%02d  %-9s %20llu %20llu %-4s %12s",
                    t->logical_id, thrmgr_life_name(t->life),
                    (unsigned long long)t->result_sum, (unsigned long long)t->expected_sum,
                    t->result_received && t->result_sum == t->expected_sum ? "yes" : "no",
                    t->result_received ? buf : "-");
    }

    report_header(rep, "Self-checks");
    if (res->cancelled) {
        report_line(rep, RPT_WARN, "Run cancelled by the user: results are partial");
    } else {
        report_check(rep, res->created + res->create_failures == cfg->thread_count,
                     "every requested thread was attempted (%d created, %d failed)",
                     res->created, res->create_failures);
        report_check(rep, res->joined == res->created, "every created thread was joined");
        report_check(rep, res->active_at_end == 0, "no thread still active after join");
        report_check(rep, res->sums_ok && res->completed == res->created,
                     "all results correct: total %llu = expected %llu",
                     (unsigned long long)res->total_sum,
                     (unsigned long long)res->expected_total);
        report_check(rep, res->same_pid, "all threads report the same PID %ld (one process)",
                     res->pid);
    }

    if (cfg->detach_demo && !res->cancelled) {
        report_header(rep, "pthread_detach()");
        if (res->detach_ran) {
            report_check(rep, res->detach_completed && res->detach_value == res->detach_expected,
                         "detached thread signalled completion via condition variable "
                         "(value %llu)", (unsigned long long)res->detach_value);
            report_line(rep, RPT_NOTE, "A detached thread cannot be joined; its resources are "
                                       "released automatically when it ends.");
            report_line(rep, RPT_NOTE, "The shared latch is reference counted so neither side "
                                       "can use it after it is freed.");
        } else {
            report_line(rep, RPT_WARN, "detached thread could not be started");
        }
    }

    if (cfg->process_demo && !res->cancelled) {
        report_header(rep, "Process vs Thread");
        report_kv(rep, "Thread wrote 999, main sees", "%ld (shared address space)",
                  res->thread_probe_after);
        report_check(rep, res->thread_probe_after == 999, "threads share the same memory");
        if (res->process_supported && res->process_ran) {
            report_kv(rep, "Child process (fork) PID", "%ld (parent PID %ld)", res->child_pid,
                      res->pid);
            report_kv(rep, "Child wrote 999, child sees", "%ld", res->process_probe_child);
            report_kv(rep, "Parent still sees", "%ld (separate copy)", res->process_probe_parent);
            report_check(rep, res->process_probe_parent == 1 && res->process_probe_child == 999,
                         "a process has its own address space (copy after fork)");
        } else if (!res->process_supported) {
            report_line(rep, RPT_WARN, "fork() is not available on this development host; "
                                       "the process part runs on NetBSD/POSIX only.");
        } else {
            report_line(rep, RPT_WARN, "fork() demonstration failed (see log)");
        }
        report_line(rep, RPT_NOTE, "Process: own address space, own PID, created by fork(), "
                                   "communicates through IPC (pipe).");
        report_line(rep, RPT_NOTE, "Thread: shares code, heap and globals with its process, "
                                   "has its own stack and registers.");
    }
}
