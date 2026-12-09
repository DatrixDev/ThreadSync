/*
 * parallel_compute.h - Module 2: Single-thread vs Multi-thread.
 *
 * Real computations (array sum, prime counting, independent block checksums)
 * executed either inline in the calling thread or split across N threads.
 * Results of both modes are compared for correctness, and execution time,
 * speedup (T1/Tn) and efficiency (speedup/n) are measured with
 * CLOCK_MONOTONIC. Multi-threading is not assumed to be faster: the measured
 * numbers are reported as they are.
 */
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
    PCOMP_STATIC = 0,   /* contiguous equal chunks                      */
    PCOMP_DYNAMIC       /* threads grab chunks from an atomic counter   */
} pcomp_schedule_t;

typedef struct {
    pcomp_workload_t workload;
    long             size;      /* elements / upper bound / number of blocks */
    int              threads;
    int              runs;
    pcomp_schedule_t schedule;
    int              block_kb;  /* block size for PCOMP_BLOCKS               */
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

/*
 * threads == 0 runs the kernel inline in the calling thread (true
 * single-thread baseline, no pthread_create at all). threads >= 1 creates
 * that many worker threads; thread creation/join time is part of the
 * measurement because it is part of the real cost of going parallel.
 */
int pcomp_execute(const pcomp_data_t *data, int threads, pcomp_schedule_t schedule,
                  uint64_t *value_out, uint64_t *elapsed_ns_out,
                  pcomp_thread_stat_t *per_thread, const int *monitor_ids);

void pcomp_default_config(pcomp_config_t *cfg);
int  pcomp_validate(const pcomp_config_t *cfg, char *err, size_t errlen);
int  pcomp_run(const pcomp_config_t *cfg, pcomp_result_t *res);
void pcomp_report(const pcomp_config_t *cfg, const pcomp_result_t *res, ts_report_t *rep);
const char *pcomp_workload_name(pcomp_workload_t workload);

#endif /* TS_PARALLEL_COMPUTE_H */
