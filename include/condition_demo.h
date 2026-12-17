
#ifndef TS_CONDITION_DEMO_H
#define TS_CONDITION_DEMO_H

#include "common.h"
#include "report.h"

typedef struct {
    int waiters;
    int signals;         
    int timeout_ms;      
    int false_wakeups;   
    int step_delay_ms;   
} cvdemo_config_t;

typedef struct {
    bool monotonic_clock;
    
    int  tickets_sent;
    int  tickets_taken;
    int  signal_wakeups;
    int  signal_false_wakeups;
    
    int      broadcast_waiters;
    int      broadcast_woken;
    uint64_t broadcast_latency_max_ns;
    
    bool     timeout_expired;
    uint64_t timeout_requested_ns;
    uint64_t timeout_measured_ns;
    bool     signalled_before_deadline;
    uint64_t signalled_after_ns;
    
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

#endif 
