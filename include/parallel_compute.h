
#ifndef TS_PARALLEL_COMPUTE_H
#define TS_PARALLEL_COMPUTE_H

#include "common.h"
#include "report.h"

typedef enum {
    PCOMP_ARRAY_SUM = 0,
    PCOMP_PRIME_COUNT,
    PCOMP_BLOCKS,
    PCOMP_WORKLOAD_COUNT
} pcomp_workload_t;

typedef enum {
    PCOMP_STATIC = 0,   
    PCOMP_DYNAMIC       
} pcomp_schedule_t;

typedef struct {
    pcomp_workload_t workload;
    long             size;      
    int              threads;
    int              runs;
    pcomp_schedule_t schedule;
    int              block_kb;  
} pcomp_config_t;

typedef struct {
    uint64_t items;
    uint64_t elapsed_ns;
} pcomp_thread_stat_t;

typedef struct {
    pcomp_workload_t workload;
    uint64_t single_value;
    uint64_t multi_value;
    bool     match;
    double   prepare_ms;
    double   single_mean_ms, single_min_ms, single_max_ms;
    double   multi_mean_ms, multi_min_ms, multi_max_ms;
    double   speedup;
    double   efficiency;
    int      threads;
    int      runs;
    uint64_t work_units;
    bool     cancelled;
    pcomp_thread_stat_t per_thread[TS_MAX_DEMO_THREADS];
} pcomp_result_t;

typedef struct pcomp_data pcomp_data_t;

int      pcomp_prepare(pcomp_workload_t workload, long size, int block_kb, pcomp_data_t **out);
void     pcomp_free(pcomp_data_t *data);
uint64_t pcomp_work_units(const pcomp_data_t *data);


int pcomp_execute(const pcomp_data_t *data, int threads, pcomp_schedule_t schedule,
                  uint64_t *value_out, uint64_t *elapsed_ns_out,
                  pcomp_thread_stat_t *per_thread, const int *monitor_ids);

void pcomp_default_config(pcomp_config_t *cfg);
int  pcomp_validate(const pcomp_config_t *cfg, char *err, size_t errlen);
int  pcomp_run(const pcomp_config_t *cfg, pcomp_result_t *res);
void pcomp_report(const pcomp_config_t *cfg, const pcomp_result_t *res, ts_report_t *rep);
const char *pcomp_workload_name(pcomp_workload_t workload);

#endif 
