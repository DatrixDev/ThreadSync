
#ifndef TS_THREAD_MANAGER_H
#define TS_THREAD_MANAGER_H

#include "common.h"
#include "report.h"

typedef struct {
    int  thread_count;    
    long iterations;      
    int  step_delay_ms;   
    bool detach_demo;
    bool process_demo;
} thrmgr_config_t;

typedef enum {
    THR_LIFE_NEW = 0,
    THR_LIFE_RUNNING,
    THR_LIFE_FINISHED,
    THR_LIFE_JOINED,
    THR_LIFE_FAILED
} thrmgr_life_t;

typedef struct {
    int           logical_id;
    thrmgr_life_t life;
    uint64_t      result_sum;      
    uint64_t      expected_sum;
    uint64_t      elapsed_ns;
    long          pid_seen;        
    bool          result_received;
} thrmgr_thread_info_t;

typedef struct {
    int      thread_count;
    int      created;
    int      create_failures;
    int      joined;
    int      completed;
    int      peak_active;
    int      active_at_end;
    long     pid;
    bool     same_pid;
    uint64_t total_sum;
    uint64_t expected_total;
    bool     sums_ok;

    bool     detach_ran;
    bool     detach_completed;
    uint64_t detach_value;
    uint64_t detach_expected;

    bool process_supported;
    bool process_ran;
    long thread_probe_after;        
    long process_probe_parent;      
    long process_probe_child;       
    long child_pid;

    uint64_t             total_ns;
    bool                 cancelled;
    thrmgr_thread_info_t threads[TS_MAX_DEMO_THREADS];
} thrmgr_result_t;

void thrmgr_default_config(thrmgr_config_t *cfg);
int  thrmgr_validate(const thrmgr_config_t *cfg, char *err, size_t errlen);
int  thrmgr_run(const thrmgr_config_t *cfg, thrmgr_result_t *res);
void thrmgr_report(const thrmgr_config_t *cfg, const thrmgr_result_t *res, ts_report_t *rep);
const char *thrmgr_life_name(thrmgr_life_t life);

#endif 
