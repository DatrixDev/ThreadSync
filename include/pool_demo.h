
#ifndef TS_POOL_DEMO_H
#define TS_POOL_DEMO_H

#include "common.h"
#include "report.h"

typedef enum {
    PDEMO_PRIME = 0,
    PDEMO_SUM,
    PDEMO_CHECKSUM,
    PDEMO_MIXED
} pdemo_task_type_t;

typedef struct {
    int               workers;
    int               queue_capacity;
    int               tasks;
    pdemo_task_type_t type;
    int               work_scale;     
    bool              nonblocking;    
} pdemo_config_t;

typedef struct {
    int      workers;
    uint64_t submitted;
    uint64_t completed;
    uint64_t failed;
    uint64_t executed_once;
    uint64_t duplicates;
    uint64_t missing;
    uint64_t wrong_results;
    uint64_t submit_retries;    
    uint64_t producer_waits;    
    uint64_t consumer_waits;    
    size_t   high_water;
    double   total_ms;
    double   throughput;
    double   avg_wait_ms;
    double   max_wait_ms;
    double   avg_exec_ms;
    uint64_t per_worker[TS_POOL_MAX_WORKERS];
    bool     ok;
    bool     cancelled;
} pdemo_result_t;

void pdemo_default_config(pdemo_config_t *cfg);
int  pdemo_validate(const pdemo_config_t *cfg, char *err, size_t errlen);
int  pdemo_run(const pdemo_config_t *cfg, pdemo_result_t *res);
void pdemo_report(const pdemo_config_t *cfg, const pdemo_result_t *res, ts_report_t *rep);

#endif 
