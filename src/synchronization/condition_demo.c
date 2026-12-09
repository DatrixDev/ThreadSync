/*
 * condition_demo.c - Module 6: Condition Variables.
 *
 * Why a condition variable: a thread must wait until some state (the
 * PREDICATE, e.g. "tickets > 0") becomes true. Polling the state in a loop
 * would waste CPU; pthread_cond_wait() instead atomically releases the mutex
 * and puts the thread to sleep until another thread signals.
 *
 * The canonical pattern, used everywhere in this file:
 *
 *     pthread_mutex_lock(&m);
 *     while (!predicate)              <- WHILE, never IF
 *         pthread_cond_wait(&cv, &m); <- releases m while sleeping
 *     ... predicate is true here, m is held ...
 *     pthread_mutex_unlock(&m);
 *
 * The while loop is required because a wakeup does not guarantee that the
 * predicate is true: another thread may have consumed the state first
 * ("stolen" wakeup), a broadcast may wake more threads than needed, and
 * POSIX explicitly allows spurious wakeups.
 */
#include "condition_demo.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "CondVar"
#define POSITION_TIMEOUT_NS (5ULL * TS_NS_PER_SEC)

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  cv;        /* waiters sleep here                     */
    pthread_cond_t  main_cv;   /* main waits until waiters are in place  */
    clockid_t       cv_clock;
    clockid_t       main_clock;
    int             step_delay_ms;
    /* phase 1 (signal) */
    int  tickets;
    bool closed;
    int  taken;
    int  wakeups;
    int  false_wakeups1;
    /* phase 2 (broadcast) / phase 4 (false wakeups) */
    int      in_wait;
    bool     gate_open;
    int      woken;
    uint64_t open_ns;
    uint64_t max_latency;
    bool     ready;
    int      false_wakeups4;
    bool     violated;
    /* phase 3 (timeout) */
    bool flag3;
} cv_shared_t;

typedef struct {
    cv_shared_t *sh;
    int          index;
    int          monitor_id;
    int          phase;
} cv_waiter_t;

void cvdemo_default_config(cvdemo_config_t *cfg)
{
    cfg->waiters = 4;
    cfg->signals = 8;
    cfg->timeout_ms = 500;
    cfg->false_wakeups = 3;
    cfg->step_delay_ms = 80;
}

int cvdemo_validate(const cvdemo_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->waiters < 1 || cfg->waiters > 32) {
        snprintf(err, errlen, "waiters must be in [1, 32]");
        return EINVAL;
    }
    if (cfg->signals < 1 || cfg->signals > 1000) {
        snprintf(err, errlen, "signals must be in [1, 1000]");
        return EINVAL;
    }
    if (cfg->timeout_ms < 10 || cfg->timeout_ms > 10000) {
        snprintf(err, errlen, "timeout must be in [10, 10000] ms");
        return EINVAL;
    }
    if (cfg->false_wakeups < 0 || cfg->false_wakeups > 100) {
        snprintf(err, errlen, "false wakeups must be in [0, 100]");
        return EINVAL;
    }
    if (cfg->step_delay_ms < 0 || cfg->step_delay_ms > 1000) {
        snprintf(err, errlen, "step delay must be in [0, 1000] ms");
        return EINVAL;
    }
    return 0;
}

/* Main thread helper (mutex held): wait until `expected` waiters are blocked
 * inside pthread_cond_wait(). A waiter increments in_wait while holding the
 * mutex and only releases it inside pthread_cond_wait(), so when the main
 * thread holds the mutex and sees in_wait == expected, they are all asleep. */
static bool wait_for_waiters(cv_shared_t *sh, int expected)
{
    uint64_t deadline = ts_now_ns() + POSITION_TIMEOUT_NS;
    while (sh->in_wait < expected) {
        uint64_t now = ts_now_ns();
        if (now >= deadline)
            return false;
        ts_cond_timedwait_ns(&sh->main_cv, &sh->lock, sh->main_clock, deadline - now);
    }
    return true;
}

/* ---------------- phase 1: pthread_cond_signal ---------------- */
static void *signal_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Waiter-%02d", w->index + 1);
    ts_lock(&sh->lock);
    for (;;) {
        while (sh->tickets == 0 && !sh->closed) {
            monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "cond_wait: tickets == 0");
            ts_cond_wait(&sh->cv, &sh->lock);
            sh->wakeups++;
            if (sh->tickets == 0 && !sh->closed)
                sh->false_wakeups1++; /* woke up but the predicate is still false */
        }
        if (sh->tickets == 0)
            break; /* closed and nothing left */
        sh->tickets--;
        sh->taken++;
        monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "took a ticket");
        monitor_add_ops(w->monitor_id, 1);
        LOG_DEBUG(MOD, "woken by signal, took a ticket");
        ts_unlock(&sh->lock);
        ts_pause_ms((uint64_t)sh->step_delay_ms / 2); /* use the ticket outside the lock */
        ts_lock(&sh->lock);
    }
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "phase 1 done");
    return NULL;
}

/* ---------------- phase 2: pthread_cond_broadcast ---------------- */
static void *broadcast_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Waiter-%02d", w->index + 1);
    ts_lock(&sh->lock);
    while (!sh->gate_open) {
        sh->in_wait++;
        ts_cond_signal(&sh->main_cv);
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "cond_wait: gate closed");
        ts_cond_wait(&sh->cv, &sh->lock);
    }
    uint64_t latency = ts_now_ns() - sh->open_ns;
    if (latency > sh->max_latency)
        sh->max_latency = latency;
    sh->woken++;
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "woken by broadcast (%.2f ms)",
                      ts_ns_to_ms(latency));
    return NULL;
}

/* ---------------- phase 4: false / spurious wakeups ---------------- */
static void *false_wakeup_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Waiter-%02d", w->index + 1);
    ts_lock(&sh->lock);
    while (!sh->ready) {
        sh->in_wait++;
        ts_cond_signal(&sh->main_cv);
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "cond_wait: ready == false");
        ts_cond_wait(&sh->cv, &sh->lock);
        if (!sh->ready) {
            /* The while loop protects us: go back to sleep. With "if" instead
             * of "while" this thread would continue with ready == false. */
            sh->false_wakeups4++;
            monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "woke, ready still false");
        }
    }
    if (!sh->ready)
        sh->violated = true; /* unreachable with the while loop */
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "ready == true, proceeding");
    return NULL;
}

/* ---------------- phase 3: pthread_cond_timedwait ---------------- */
typedef struct {
    cv_shared_t *sh;
    int          monitor_id;
    uint64_t     timeout_ns;
    bool         expired;
    uint64_t     measured_ns;
} cv_timer_t;

static void *timed_waiter(void *p)
{
    cv_timer_t *t = p;
    cv_shared_t *sh = t->sh;
    logger_set_thread_name("TimedWaiter");
    uint64_t t0 = ts_now_ns();
    uint64_t deadline = t0 + t->timeout_ns;
    ts_lock(&sh->lock);
    while (!sh->flag3) {
        uint64_t now = ts_now_ns();
        if (now >= deadline) {
            t->expired = true;
            break;
        }
        monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "cond_timedwait %.0f ms",
                          ts_ns_to_ms(t->timeout_ns));
        if (ts_cond_timedwait_ns(&sh->cv, &sh->lock, sh->cv_clock, deadline - now) == ETIMEDOUT &&
            !sh->flag3) {
            t->expired = true;
            break;
        }
    }
    ts_unlock(&sh->lock);
    t->measured_ns = ts_now_ns() - t0;
    monitor_set_state(t->monitor_id, TS_THREAD_FINISHED, "%s", t->expired ? "ETIMEDOUT" : "signalled");
    return NULL;
}

/* Runs `count` threads of the given function and returns how many started. */
static int start_waiters(pthread_t *tids, cv_waiter_t *waiters, int count, cv_shared_t *sh,
                         void *(*fn)(void *), int phase)
{
    int created = 0;
    for (int i = 0; i < count; i++) {
        waiters[i].sh = sh;
        waiters[i].index = i;
        waiters[i].phase = phase;
        waiters[i].monitor_id = monitor_register("waiter", "P%d-Waiter-%02d", phase, i + 1);
        if (pthread_create(&tids[i], NULL, fn, &waiters[i]) != 0) {
            LOG_ERROR(MOD, "pthread_create failed in phase %d", phase);
            break;
        }
        created++;
    }
    return created;
}

int cvdemo_run(const cvdemo_config_t *cfg, cvdemo_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (cvdemo_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    cv_shared_t *sh = calloc(1, sizeof *sh);
    pthread_t *tids = calloc((size_t)cfg->waiters, sizeof *tids);
    cv_waiter_t *waiters = calloc((size_t)cfg->waiters, sizeof *waiters);
    if (sh == NULL || tids == NULL || waiters == NULL) {
        free(sh);
        free(tids);
        free(waiters);
        return ENOMEM;
    }
    TS_PT_CHECK(pthread_mutex_init(&sh->lock, NULL));
    TS_PT_CHECK(ts_cond_init_clock(&sh->cv, &sh->cv_clock));
    TS_PT_CHECK(ts_cond_init_clock(&sh->main_cv, &sh->main_clock));
    sh->step_delay_ms = cfg->step_delay_ms;
    res->monotonic_clock = sh->cv_clock == CLOCK_MONOTONIC;
    uint64_t t_start = ts_now_ns();
    monitor_set_progress(0, 4);
    int n = cfg->waiters;

    /* ===== Phase 1: signal wakes ONE waiter per ticket ===== */
    monitor_set_status("phase 1/4: pthread_cond_signal() - one ticket wakes one waiter");
    LOG_INFO(MOD, "phase 1: %d waiters, %d tickets via pthread_cond_signal", n, cfg->signals);
    int created = start_waiters(tids, waiters, n, sh, signal_waiter, 1);
    if (created != n)
        res->phase_errors++;
    for (int i = 0; i < cfg->signals; i++) {
        if (!ts_pause_ms((uint64_t)cfg->step_delay_ms))
            break;
        ts_lock(&sh->lock);
        sh->tickets++;
        res->tickets_sent++;
        monitor_set_gauge(0, "Tickets available", sh->tickets, cfg->signals);
        ts_cond_signal(&sh->cv); /* wake exactly one waiter (if any) */
        ts_unlock(&sh->lock);
    }
    ts_lock(&sh->lock);
    sh->closed = true;           /* always release the waiters, even when cancelled */
    ts_cond_broadcast(&sh->cv);
    ts_unlock(&sh->lock);
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    res->tickets_taken = sh->taken;
    res->signal_wakeups = sh->wakeups;
    res->signal_false_wakeups = sh->false_wakeups1;
    monitor_add_progress(1);

    /* ===== Phase 2: broadcast wakes ALL waiters ===== */
    if (!ts_cancel_requested()) {
        monitor_set_status("phase 2/4: pthread_cond_broadcast() - open the gate for all");
        LOG_INFO(MOD, "phase 2: broadcast to %d waiters", n);
        sh->in_wait = 0;
        created = start_waiters(tids, waiters, n, sh, broadcast_waiter, 2);
        res->broadcast_waiters = created;
        if (created != n)
            res->phase_errors++;
        ts_lock(&sh->lock);
        if (!wait_for_waiters(sh, created))
            res->phase_errors++;
        ts_unlock(&sh->lock);
        ts_pause_ms((uint64_t)cfg->step_delay_ms * 3);
        ts_lock(&sh->lock);
        sh->gate_open = true;
        sh->open_ns = ts_now_ns();
        ts_cond_broadcast(&sh->cv); /* every waiter wakes up */
        ts_unlock(&sh->lock);
        for (int i = 0; i < created; i++)
            TS_PT_CHECK(pthread_join(tids[i], NULL));
        res->broadcast_woken = sh->woken;
        res->broadcast_latency_max_ns = sh->max_latency;
    }
    monitor_add_progress(1);

    /* ===== Phase 3: timed wait (expire, then succeed) ===== */
    if (!ts_cancel_requested()) {
        monitor_set_status("phase 3/4: pthread_cond_timedwait() - timeout");
        LOG_INFO(MOD, "phase 3: timed wait of %d ms that nobody signals", cfg->timeout_ms);
        cv_timer_t timer = { sh, monitor_register("timer", "TimedWaiter-A"),
                             (uint64_t)cfg->timeout_ms * TS_NS_PER_MS, false, 0 };
        pthread_t tid;
        if (pthread_create(&tid, NULL, timed_waiter, &timer) == 0) {
            TS_PT_CHECK(pthread_join(tid, NULL));
            res->timeout_expired = timer.expired;
            res->timeout_requested_ns = timer.timeout_ns;
            res->timeout_measured_ns = timer.measured_ns;
        }
        cv_timer_t timer2 = { sh, monitor_register("timer", "TimedWaiter-B"),
                              (uint64_t)cfg->timeout_ms * TS_NS_PER_MS, false, 0 };
        if (pthread_create(&tid, NULL, timed_waiter, &timer2) == 0) {
            ts_pause_ms((uint64_t)cfg->timeout_ms / 2);
            ts_lock(&sh->lock);
            sh->flag3 = true;
            ts_cond_broadcast(&sh->cv); /* signalled before the deadline */
            ts_unlock(&sh->lock);
            TS_PT_CHECK(pthread_join(tid, NULL));
            res->signalled_before_deadline = !timer2.expired;
            res->signalled_after_ns = timer2.measured_ns;
        }
    }
    monitor_add_progress(1);

    /* ===== Phase 4: wakeups with a false predicate ===== */
    res->predicate_always_true_on_exit = true;
    if (!ts_cancel_requested()) {
        monitor_set_status("phase 4/4: wakeups while the predicate is still false");
        LOG_INFO(MOD, "phase 4: %d broadcasts with ready == false", cfg->false_wakeups);
        sh->in_wait = 0;
        sh->ready = false;
        created = start_waiters(tids, waiters, n, sh, false_wakeup_waiter, 4);
        if (created != n)
            res->phase_errors++;
        ts_lock(&sh->lock);
        for (int f = 0; f < cfg->false_wakeups; f++) {
            if (!wait_for_waiters(sh, created)) {
                res->phase_errors++;
                break;
            }
            sh->in_wait = 0;
            ts_cond_broadcast(&sh->cv); /* predicate NOT changed: false wakeups */
            res->false_broadcasts++;
            monitor_set_gauge(1, "False broadcasts", res->false_broadcasts, cfg->false_wakeups);
            ts_unlock(&sh->lock);
            bool keep_going = ts_pause_ms((uint64_t)cfg->step_delay_ms);
            ts_lock(&sh->lock);
            if (!keep_going)
                break;
        }
        wait_for_waiters(sh, created);
        sh->ready = true;            /* now make the predicate true */
        ts_cond_broadcast(&sh->cv);
        ts_unlock(&sh->lock);
        for (int i = 0; i < created; i++)
            TS_PT_CHECK(pthread_join(tids[i], NULL));
        res->false_wakeups_observed = sh->false_wakeups4;
        res->predicate_always_true_on_exit = !sh->violated;
    }
    monitor_add_progress(1);

    res->elapsed_ns = ts_now_ns() - t_start;
    res->cancelled = ts_cancel_requested();
    TS_PT_CHECK(pthread_cond_destroy(&sh->cv));
    TS_PT_CHECK(pthread_cond_destroy(&sh->main_cv));
    TS_PT_CHECK(pthread_mutex_destroy(&sh->lock));
    free(sh);
    free(tids);
    free(waiters);
    monitor_set_status("finished");
    return 0;
}

void cvdemo_report(const cvdemo_config_t *cfg, const cvdemo_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Cau hinh");
    report_kv(rep, "Thread cho moi giai doan", "%d", cfg->waiters);
    report_kv(rep, "Dong ho cho co gioi han", "%s", res->monotonic_clock
                                                     ? "CLOCK_MONOTONIC (condattr_setclock)"
                                                     : "CLOCK_REALTIME (default)");
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Run cancelled: some phases were skipped");

    report_header(rep, "Phase 1 - pthread_cond_signal()");
    report_kv(rep, "Tickets signalled / taken", "%d / %d", res->tickets_sent, res->tickets_taken);
    report_kv(rep, "Wakeups (returns from wait)", "%d", res->signal_wakeups);
    report_kv(rep, "Wakeups with false predicate", "%d", res->signal_false_wakeups);
    report_check(rep, res->tickets_taken == res->tickets_sent,
                 "every signalled ticket was consumed exactly once");

    if (res->broadcast_waiters > 0) {
        report_header(rep, "Phase 2 - pthread_cond_broadcast()");
        report_kv(rep, "Waiters woken", "%d / %d", res->broadcast_woken, res->broadcast_waiters);
        report_kv(rep, "Max wake-up latency", "%.3f ms", ts_ns_to_ms(res->broadcast_latency_max_ns));
        report_check(rep, res->broadcast_woken == res->broadcast_waiters,
                     "one broadcast woke all waiting threads");
    }
    if (res->timeout_requested_ns > 0) {
        report_header(rep, "Phase 3 - pthread_cond_timedwait()");
        report_kv(rep, "Requested timeout", "%.1f ms", ts_ns_to_ms(res->timeout_requested_ns));
        report_kv(rep, "Measured wait", "%.1f ms", ts_ns_to_ms(res->timeout_measured_ns));
        report_check(rep, res->timeout_expired &&
                              res->timeout_measured_ns + 2 * TS_NS_PER_MS >= res->timeout_requested_ns,
                     "timed wait returned ETIMEDOUT after the deadline");
        report_check(rep, res->signalled_before_deadline,
                     "second timed wait was signalled after %.1f ms (before the deadline)",
                     ts_ns_to_ms(res->signalled_after_ns));
    }
    if (res->false_broadcasts > 0 || cfg->false_wakeups == 0) {
        report_header(rep, "Phase 4 - wakeups with a false predicate");
        report_kv(rep, "Broadcasts without changing state", "%d", res->false_broadcasts);
        report_kv(rep, "False wakeups observed", "%d (induced: %d)", res->false_wakeups_observed,
                  res->false_broadcasts * cfg->waiters);
        report_check(rep, res->predicate_always_true_on_exit,
                     "no waiter continued while the predicate was false (while loop)");
        report_line(rep, RPT_NOTE, "Real spurious wakeups cannot be forced on demand; they are "
                                   "reproduced here by broadcasts that do not change the state.");
    }
    if (res->phase_errors > 0)
        report_check(rep, false, "%d waiter startup or synchronization errors", res->phase_errors);
    report_line(rep, RPT_NOTE, "Always test the predicate in a while loop around "
                               "pthread_cond_wait(), with the mutex held.");
    report_line(rep, RPT_NOTE, "No busy waiting: waiting threads sleep inside the kernel until "
                               "signalled.");
}
