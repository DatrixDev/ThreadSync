
#include "race_condition.h"

#include "platform.h"

#include <sched.h>
#include <stdlib.h>

typedef struct {
    long long *counter;
    long       iterations;
    int        yield_every;
} unsafe_arg_t;

static void *unsafe_worker(void *p)
{
    unsafe_arg_t *a = p;
    for (long i = 0; i < a->iterations; i++) {
        long long v = *a->counter; 
        if (a->yield_every > 0 && i % a->yield_every == 0)
            sched_yield();
        *a->counter = v + 1;       
    }
    return NULL;
}

long long race_unsafe_counter(int threads, long iterations, int yield_every, double *elapsed_ms)
{
    long long counter = 0;
    pthread_t tids[TS_MAX_DEMO_THREADS];
    unsafe_arg_t arg = { &counter, iterations, yield_every };
    if (threads > TS_MAX_DEMO_THREADS)
        threads = TS_MAX_DEMO_THREADS;
    uint64_t t0 = ts_now_ns();
    int created = 0;
    for (int i = 0; i < threads; i++) {
        if (pthread_create(&tids[i], NULL, unsafe_worker, &arg) != 0)
            break;
        created++;
    }
    for (int i = 0; i < created; i++)
        pthread_join(tids[i], NULL);
    *elapsed_ms = ts_ns_to_ms(ts_now_ns() - t0);
    return counter; 
}
