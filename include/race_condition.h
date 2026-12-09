/*
 * race_condition.h - Module 3: Race Condition Demonstration.
 *
 * Lost updates are produced FOR REAL, without undefined behaviour, by using
 * C11 atomics with a separate load and store (read-modify-write split in two
 * steps). Each individual access is atomic (no data race in the C11 sense),
 * but the increment as a whole is not, so concurrent threads overwrite each
 * other's updates exactly like the classic race condition.
 *
 * RACE_MODE_UNSAFE_UB is an optional experiment that uses a plain variable
 * (a genuine data race = undefined behaviour). It lives in its own file
 * (src/demos/race_unsafe.c), must be selected explicitly and is never used by
 * any other part of the system.
 */
#ifndef TS_RACE_CONDITION_H
#define TS_RACE_CONDITION_H

#include "common.h"
#include "report.h"

typedef enum {
    RACE_COUNTER = 0,    /* shared counter, N threads x M increments        */
    RACE_INVENTORY,      /* check-then-act stock decrement (overselling)    */
    RACE_BANK            /* deposits and withdrawals that should cancel out */
} race_scenario_t;

typedef enum {
    RACE_MODE_COMPARE = 0,  /* run load/store, mutex and atomic side by side */
    RACE_MODE_LOADSTORE,    /* unsynchronized (atomic load + atomic store)   */
    RACE_MODE_MUTEX,        /* pthread_mutex protected                       */
    RACE_MODE_ATOMIC,       /* atomic read-modify-write / CAS                */
    RACE_MODE_UNSAFE_UB     /* EXPERIMENTAL: plain variable, undefined beh.  */
} race_mode_t;

typedef struct {
    race_scenario_t scenario;
    race_mode_t     mode;
    int             threads;
    long            iterations;   /* operations per thread                    */
    int             yield_every;  /* sched_yield() inside the race window,    */
                                  /* every N ops (0 = never)                  */
} race_config_t;

typedef struct {
    race_mode_t mode;
    long long   expected;      /* value a correct program must produce      */
    long long   actual;        /* value really observed                     */
    long long   lost;          /* |expected - actual|                       */
    double      error_rate;    /* lost / expected                           */
    double      elapsed_ms;
    long long   initial;       /* inventory/bank initial value              */
    long long   successful_ops;/* inventory: number of successful sales     */
    bool        consistent;
} race_run_t;

typedef struct {
    race_scenario_t scenario;
    int             count;
    race_run_t      runs[4];
    bool            cancelled;
} race_result_t;

void race_default_config(race_config_t *cfg);
int  race_validate(const race_config_t *cfg, char *err, size_t errlen);
int  race_run(const race_config_t *cfg, race_result_t *res);
void race_report(const race_config_t *cfg, const race_result_t *res, ts_report_t *rep);
const char *race_mode_name(race_mode_t mode);
const char *race_scenario_name(race_scenario_t scenario);

/* Implemented in src/demos/race_unsafe.c (experimental, undefined behaviour). */
long long race_unsafe_counter(int threads, long iterations, int yield_every,
                              double *elapsed_ms);

#endif /* TS_RACE_CONDITION_H */
