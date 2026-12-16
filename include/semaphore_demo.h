
#ifndef TS_SEMAPHORE_DEMO_H
#define TS_SEMAPHORE_DEMO_H

#include "common.h"
#include "report.h"

typedef struct {
    int threads;
    int resources;
    int rounds;     
    int hold_ms;
    int think_ms;
} semdemo_config_t;

typedef struct {
    int      threads;
    int      resources;
    long     expected_acquisitions;
    long     acquisitions;
    long     immediate;        
    long     contended;        
    uint64_t wait_ns_total;
    uint64_t wait_ns_max;
    int      max_concurrent;
    int      max_waiting;
    uint64_t busy_ns_total;
    uint64_t elapsed_ns;
    double   utilization;      
    long     slot_uses[TS_MAX_RESOURCES];
    long     slot_errors;      
    bool     limit_respected;
    bool     cancelled;
} semdemo_result_t;

void semdemo_default_config(semdemo_config_t *cfg);
int  semdemo_validate(const semdemo_config_t *cfg, char *err, size_t errlen);
int  semdemo_run(const semdemo_config_t *cfg, semdemo_result_t *res);
void semdemo_report(const semdemo_config_t *cfg, const semdemo_result_t *res, ts_report_t *rep);


int semdemo_self_test(char *msg, size_t len);

#endif 
