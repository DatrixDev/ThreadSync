/*
 * mutex_demo.h - Module 4: Mutex Synchronization.
 *
 * Several threads repeatedly enter a critical section that performs a
 * read-modify-write on a shared ledger and holds it for a while (simulated
 * work). The module measures lock wait time, number of accesses, trylock
 * failures (contention) and verifies mutual exclusion with an occupancy
 * counter. Mode NONE (no lock) shows what goes wrong without the mutex.
 */
#ifndef TS_MUTEX_DEMO_H
#define TS_MUTEX_DEMO_H

#include "common.h"
#include "report.h"

typedef enum {
    MTX_MODE_COMPARE = 0,   /* NONE, LOCK and TRYLOCK one after another */
    MTX_MODE_LOCK,          /* pthread_mutex_lock()                     */
    MTX_MODE_TRYLOCK,       /* pthread_mutex_trylock() + fallback       */
    MTX_MODE_NONE           /* no synchronization (atomic load/store)   */
} mtx_mode_t;

typedef struct {
    int        threads;
    int        iterations;  /* critical-section entries per thread */
    int        hold_us;     /* time spent inside the critical section */
    int        think_us;    /* time spent outside (non-critical work) */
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
    int        max_occupancy;   /* must be 1 when the mutex is used */
    long       overlap_events;  /* entries that found someone inside */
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

#endif /* TS_MUTEX_DEMO_H */
