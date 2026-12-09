/*
 * semaphore_demo.h - Module 5: Semaphore Synchronization.
 *
 * A counting POSIX semaphore (sem_init with pshared = 0) guards a pool of R
 * identical resources requested by N threads. At most R threads may use a
 * resource at the same time; the others wait in sem_wait(). The module
 * verifies that the limit is never exceeded and measures utilization.
 */
#ifndef TS_SEMAPHORE_DEMO_H
#define TS_SEMAPHORE_DEMO_H

#include "common.h"
#include "report.h"

typedef struct {
    int threads;
    int resources;
    int rounds;     /* resource uses per thread */
    int hold_ms;
    int think_ms;
} semdemo_config_t;

typedef struct {
    int      threads;
    int      resources;
    long     expected_acquisitions;
    long     acquisitions;
    long     immediate;        /* sem_trywait() succeeded          */
    long     contended;        /* had to block in sem_wait()       */
    uint64_t wait_ns_total;
    uint64_t wait_ns_max;
    int      max_concurrent;
    int      max_waiting;
    uint64_t busy_ns_total;
    uint64_t elapsed_ns;
    double   utilization;      /* busy time / (R * elapsed)        */
    long     slot_uses[TS_MAX_RESOURCES];
    long     slot_errors;      /* no free slot after sem_wait: bug */
    bool     limit_respected;
    bool     cancelled;
} semdemo_result_t;

void semdemo_default_config(semdemo_config_t *cfg);
int  semdemo_validate(const semdemo_config_t *cfg, char *err, size_t errlen);
int  semdemo_run(const semdemo_config_t *cfg, semdemo_result_t *res);
void semdemo_report(const semdemo_config_t *cfg, const semdemo_result_t *res, ts_report_t *rep);

/* Runtime compatibility check of unnamed POSIX semaphores on this system. */
int semdemo_self_test(char *msg, size_t len);

#endif /* TS_SEMAPHORE_DEMO_H */
