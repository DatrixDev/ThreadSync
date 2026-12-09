/*
 * condition_demo.h - Module 6: Condition Variables.
 *
 * Four phases, each using a mutex + condition variable with the predicate
 * always re-checked in a while loop:
 *   1. signal    - pthread_cond_signal() hands out tickets one by one;
 *   2. broadcast - pthread_cond_broadcast() opens a gate for all waiters;
 *   3. timeout   - pthread_cond_timedwait() expiring, then succeeding;
 *   4. false wakeups - broadcasts sent WITHOUT making the predicate true
 *      (this is how we reproduce the effect of spurious wakeups, which POSIX
 *      allows but which cannot be forced on demand) and the while loop sends
 *      every waiter back to sleep.
 */
#ifndef TS_CONDITION_DEMO_H
#define TS_CONDITION_DEMO_H

#include "common.h"
#include "report.h"

typedef struct {
    int waiters;
    int signals;         /* tickets produced in phase 1          */
    int timeout_ms;      /* timeout used in phase 3              */
    int false_wakeups;   /* predicate-false broadcasts (phase 4) */
    int step_delay_ms;   /* pacing so the TUI can show waiting   */
} cvdemo_config_t;

typedef struct {
    bool monotonic_clock;
    /* phase 1: signal */
    int  tickets_sent;
    int  tickets_taken;
    int  signal_wakeups;
    int  signal_false_wakeups;
    /* phase 2: broadcast */
    int      broadcast_waiters;
    int      broadcast_woken;
    uint64_t broadcast_latency_max_ns;
    /* phase 3: timeout */
    bool     timeout_expired;
    uint64_t timeout_requested_ns;
    uint64_t timeout_measured_ns;
    bool     signalled_before_deadline;
    uint64_t signalled_after_ns;
    /* phase 4: false wakeups */
    int  false_broadcasts;
    int  false_wakeups_observed;
    bool predicate_always_true_on_exit;
    int  phase_errors;
    uint64_t elapsed_ns;
    bool     cancelled;
} cvdemo_result_t;

void cvdemo_default_config(cvdemo_config_t *cfg);
int  cvdemo_validate(const cvdemo_config_t *cfg, char *err, size_t errlen);
int  cvdemo_run(const cvdemo_config_t *cfg, cvdemo_result_t *res);
void cvdemo_report(const cvdemo_config_t *cfg, const cvdemo_result_t *res, ts_report_t *rep);

#endif /* TS_CONDITION_DEMO_H */
