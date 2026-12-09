/*
 * sync_utils.c - Checked synchronization wrappers, start gate and barrier.
 */
#include "sync_utils.h"

#include "platform.h"

void ts_lock(pthread_mutex_t *m) { TS_PT_CHECK(pthread_mutex_lock(m)); }
void ts_unlock(pthread_mutex_t *m) { TS_PT_CHECK(pthread_mutex_unlock(m)); }
void ts_cond_wait(pthread_cond_t *cv, pthread_mutex_t *m) { TS_PT_CHECK(pthread_cond_wait(cv, m)); }
void ts_cond_signal(pthread_cond_t *cv) { TS_PT_CHECK(pthread_cond_signal(cv)); }
void ts_cond_broadcast(pthread_cond_t *cv) { TS_PT_CHECK(pthread_cond_broadcast(cv)); }

int ts_cond_init_clock(pthread_cond_t *cv, clockid_t *clock_out)
{
    pthread_condattr_t attr;
    int rc = pthread_condattr_init(&attr);
    if (rc != 0)
        return rc;
    /* A monotonic clock is immune to wall-clock changes (NTP, date). If the
     * implementation refuses it, the attribute keeps CLOCK_REALTIME. */
    clockid_t clk = CLOCK_REALTIME;
    if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0)
        clk = CLOCK_MONOTONIC;
    rc = pthread_cond_init(cv, &attr);
    pthread_condattr_destroy(&attr);
    if (rc == 0 && clock_out != NULL)
        *clock_out = clk;
    return rc;
}

int ts_cond_timedwait_ns(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                         uint64_t timeout_ns)
{
    struct timespec deadline;
    ts_deadline_after(clock_id, timeout_ns, &deadline);
    return ts_cond_wait_until(cv, m, clock_id, &deadline);
}

int ts_cond_wait_until(pthread_cond_t *cv, pthread_mutex_t *m, clockid_t clock_id,
                       const struct timespec *deadline)
{
    int rc = pthread_cond_timedwait(cv, m, deadline);
    if (rc == ETIMEDOUT) {
        struct timespec now;
        if (clock_gettime(clock_id, &now) != 0)
            TS_FATAL("clock_gettime thất bại: errno %d", errno);
        if (now.tv_sec < deadline->tv_sec ||
            (now.tv_sec == deadline->tv_sec && now.tv_nsec < deadline->tv_nsec))
            return 0; /* Mutex reacquired: let the caller check for a concurrent signal. */
    }
    if (rc != 0 && rc != ETIMEDOUT)
        TS_FATAL("pthread_cond_timedwait thất bại: %d", rc);
    return rc;
}

int ts_sem_trywait(sem_t *sem)
{
    int rc;
    do {
        rc = sem_trywait(sem);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0 && errno != EAGAIN)
        TS_FATAL("sem_trywait thất bại: errno %d", errno);
    return rc;
}

void ts_sem_wait(sem_t *sem)
{
    while (sem_wait(sem) != 0) {
        if (errno != EINTR)
            TS_FATAL("sem_wait thất bại: errno %d", errno);
    }
}

void ts_sem_post(sem_t *sem)
{
    if (sem_post(sem) != 0)
        TS_FATAL("sem_post thất bại: errno %d", errno);
}

/* ---------------- start gate ---------------- */

int ts_gate_init(ts_gate_t *gate)
{
    int rc = pthread_mutex_init(&gate->lock, NULL);
    if (rc != 0)
        return rc;
    rc = pthread_cond_init(&gate->cv, NULL);
    if (rc != 0) {
        pthread_mutex_destroy(&gate->lock);
        return rc;
    }
    gate->open = false;
    return 0;
}

void ts_gate_destroy(ts_gate_t *gate)
{
    pthread_cond_destroy(&gate->cv);
    pthread_mutex_destroy(&gate->lock);
}

void ts_gate_open(ts_gate_t *gate)
{
    ts_lock(&gate->lock);
    gate->open = true;
    ts_cond_broadcast(&gate->cv); /* wake every thread waiting at the gate */
    ts_unlock(&gate->lock);
}

void ts_gate_wait(ts_gate_t *gate)
{
    ts_lock(&gate->lock);
    while (!gate->open) /* while, not if: spurious wakeups are allowed */
        ts_cond_wait(&gate->cv, &gate->lock);
    ts_unlock(&gate->lock);
}

/* ---------------- barrier with timeout ---------------- */

int ts_barrier_init(ts_barrier_t *b, int parties)
{
    if (parties <= 0)
        return EINVAL;
    int rc = pthread_mutex_init(&b->lock, NULL);
    if (rc != 0)
        return rc;
    rc = ts_cond_init_clock(&b->cv, &b->clock_id);
    if (rc != 0) {
        pthread_mutex_destroy(&b->lock);
        return rc;
    }
    b->parties = parties;
    b->arrived = 0;
    b->generation = 0;
    b->broken = false;
    return 0;
}

void ts_barrier_break(ts_barrier_t *b)
{
    ts_lock(&b->lock);
    b->broken = true;
    ts_cond_broadcast(&b->cv);
    ts_unlock(&b->lock);
}

void ts_barrier_destroy(ts_barrier_t *b)
{
    pthread_cond_destroy(&b->cv);
    pthread_mutex_destroy(&b->lock);
}

int ts_barrier_wait(ts_barrier_t *b, uint64_t timeout_ms)
{
    ts_lock(&b->lock);
    if (b->broken) {
        ts_unlock(&b->lock);
        return ECANCELED;
    }
    unsigned long my_generation = b->generation;
    if (++b->arrived == b->parties) {
        /* Last thread: start a new generation and release everybody. */
        b->arrived = 0;
        b->generation++;
        ts_cond_broadcast(&b->cv);
        ts_unlock(&b->lock);
        return 0;
    }
    uint64_t deadline = ts_now_ns() + timeout_ms * TS_NS_PER_MS;
    while (my_generation == b->generation && !b->broken) {
        uint64_t now = ts_now_ns();
        if (now >= deadline) {
            b->broken = true; /* release the others instead of hanging */
            ts_cond_broadcast(&b->cv);
            ts_unlock(&b->lock);
            return ETIMEDOUT;
        }
        ts_cond_timedwait_ns(&b->cv, &b->lock, b->clock_id, deadline - now);
    }
    int rc = (my_generation != b->generation) ? 0 : ECANCELED;
    ts_unlock(&b->lock);
    return rc;
}

void ts_atomic_max_int(atomic_int *target, int value)
{
    int current = atomic_load(target);
    while (value > current && !atomic_compare_exchange_weak(target, &current, value)) {
        /* current was reloaded by the failed CAS: retry */
    }
}

void ts_atomic_max_u64(atomic_uint_fast64_t *target, uint64_t value)
{
    uint_fast64_t current = atomic_load(target);
    while (value > current && !atomic_compare_exchange_weak(target, &current, value)) {
    }
}
