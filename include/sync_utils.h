/*
 * sync_utils.h - Checked wrappers around POSIX synchronization calls plus two
 * small helpers built from a mutex and a condition variable:
 *
 *   ts_gate_t    - a one-shot "start gate": threads wait until it is opened,
 *                  used so that all threads of a measurement start together.
 *   ts_barrier_t - a reusable barrier with a timeout (pthread_barrier_t has no
 *                  timeout, and a demo must never hang forever).
 *
 * The educational modules call the raw pthread_* / sem_* functions directly
 * so that students can see the API; infrastructure code uses these wrappers
 * to keep every return value checked without cluttering the logic.
 */
#ifndef TS_SYNC_UTILS_H
#define TS_SYNC_UTILS_H

#include "common.h"

#include <semaphore.h>
#include <stdatomic.h>
#include <time.h>

void ts_lock(pthread_mutex_t *m);
void ts_unlock(pthread_mutex_t *m);
void ts_cond_wait(pthread_cond_t *cv, pthread_mutex_t *m);
void ts_cond_signal(pthread_cond_t *cv);
void ts_cond_broadcast(pthread_cond_t *cv);

/*
 * Initializes a condition variable that uses CLOCK_MONOTONIC when the
 * implementation supports pthread_condattr_setclock(), otherwise the default
 * CLOCK_REALTIME. The clock actually used is returned in *clock_out and must
 * be passed to ts_cond_timedwait_ns().
 */
int ts_cond_init_clock(pthread_cond_t *cv, clockid_t *clock_out);

/* Returns 0 when signalled (or spuriously woken) and ETIMEDOUT on timeout. */
/* 0 asks the caller to recheck its predicate, including after an early timer
 * wakeup. Reuse the same absolute deadline throughout the predicate loop. */
int ts_cond_wait_until(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                       const struct timespec *deadline);
int ts_cond_timedwait_ns(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                         uint64_t timeout_ns);

/* sem_wait() that transparently restarts after EINTR. */
int ts_sem_trywait(sem_t *sem);
void ts_sem_wait(sem_t *sem);
void ts_sem_post(sem_t *sem);

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  cv;
    bool            open;
} ts_gate_t;

int  ts_gate_init(ts_gate_t *gate);
void ts_gate_destroy(ts_gate_t *gate);
void ts_gate_open(ts_gate_t *gate);
void ts_gate_wait(ts_gate_t *gate);

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  cv;
    clockid_t       clock_id;
    int             parties;
    int             arrived;
    unsigned long   generation;
    bool            broken;
} ts_barrier_t;

int  ts_barrier_init(ts_barrier_t *barrier, int parties);
void ts_barrier_break(ts_barrier_t *barrier);
void ts_barrier_destroy(ts_barrier_t *barrier);
/* 0 on success, ETIMEDOUT if not all parties arrived in time (barrier breaks). */
int  ts_barrier_wait(ts_barrier_t *barrier, uint64_t timeout_ms);

/* Lock-free maximum update for statistics ("peak active threads"). */
void ts_atomic_max_int(atomic_int *target, int value);
void ts_atomic_max_u64(atomic_uint_fast64_t *target, uint64_t value);

#endif /* TS_SYNC_UTILS_H */
