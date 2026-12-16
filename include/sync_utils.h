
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


int ts_cond_init_clock(pthread_cond_t *cv, clockid_t *clock_out);



int ts_cond_wait_until(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                       const struct timespec *deadline);
int ts_cond_timedwait_ns(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                         uint64_t timeout_ns);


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

int  ts_barrier_wait(ts_barrier_t *barrier, uint64_t timeout_ms);


void ts_atomic_max_int(atomic_int *target, int value);
void ts_atomic_max_u64(atomic_uint_fast64_t *target, uint64_t value);

#endif 
