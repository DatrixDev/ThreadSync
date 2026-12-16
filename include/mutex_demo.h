
#ifndef TS_MUTEX_DEMO_H
#define TS_MUTEX_DEMO_H

#include "common.h"
#include "report.h"

typedef enum {
    MTX_MODE_COMPARE = 0,   
    MTX_MODE_LOCK,          
    MTX_MODE_TRYLOCK,       
    MTX_MODE_NONE           
} mtx_mode_t;

typedef struct {
    int        threads;
    int        iterations;  
    int        hold_us;     
    int        think_us;    
    mtx_mode_t mode;
} mtx_config_t;

typedef struct {
    long     accesses;
    long     try_failures;
    uint64_t wait_ns_total;
    uint64_t wait_ns_max;
} mtx_thread_stat_t;

typedef struct {
    mtx_mode_t mode;
    int        threads;
    long       expected;
    long       actual;
    int        max_occupancy;   
    long       overlap_events;  
    long       accesses;
    long       try_failures;
    long       fallback_locks;
    uint64_t   wait_ns_total;
    uint64_t   wait_ns_max;
    uint64_t   elapsed_ns;
    mtx_thread_stat_t per_thread[TS_MAX_DEMO_THREADS];
} mtx_run_t;

typedef struct {
    int       count;
    mtx_run_t runs[3];
    bool      cancelled;
} mtx_result_t;

void mtx_default_config(mtx_config_t *cfg);
int  mtx_validate(const mtx_config_t *cfg, char *err, size_t errlen);
int  mtx_run(const mtx_config_t *cfg, mtx_result_t *res);
void mtx_report(const mtx_config_t *cfg, const mtx_result_t *res, ts_report_t *rep);
const char *mtx_mode_name(mtx_mode_t mode);

#endif 
