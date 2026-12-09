/*
 * producer_consumer.h - Module 7: Producer-Consumer (bounded buffer).
 *
 * The bounded buffer is a circular queue protected either by
 *   - a mutex + two condition variables (not_full / not_empty), or
 *   - a mutex + two counting semaphores (empty slots / full slots).
 * Producers never write into a full buffer, consumers never read from an
 * empty buffer, every item is consumed exactly once (verified with a
 * per-item counter) and termination is clean in both variants.
 */
#ifndef TS_PRODUCER_CONSUMER_H
#define TS_PRODUCER_CONSUMER_H

#include "common.h"
#include "report.h"

typedef enum {
    PC_SYNC_CONDVAR = 0,
    PC_SYNC_SEMAPHORE
} pc_sync_t;

typedef struct {
    int       producers;
    int       consumers;
    int       buffer_size;
    long      items;        /* total number of items to transfer */
    int       produce_us;   /* simulated production time per item */
    int       consume_us;   /* simulated processing time per item */
    pc_sync_t sync;
} pc_config_t;

typedef struct {
    pc_sync_t sync;
    long      produced;
    long      consumed;
    long      lost;
    long      duplicates;
    int       max_fill;
    long      producer_waits;   /* producer found the buffer full  */
    long      consumer_waits;   /* consumer found the buffer empty */
    uint64_t  elapsed_ns;
    double    throughput;       /* items per second */
    long      per_producer[TS_MAX_DEMO_THREADS];
    long      per_consumer[TS_MAX_DEMO_THREADS];
    bool      ok;
    bool      cancelled;
} pc_result_t;

void pc_default_config(pc_config_t *cfg);
int  pc_validate(const pc_config_t *cfg, char *err, size_t errlen);
int  pc_run(const pc_config_t *cfg, pc_result_t *res);
void pc_report(const pc_config_t *cfg, const pc_result_t *res, ts_report_t *rep);
const char *pc_sync_name(pc_sync_t sync);

#endif /* TS_PRODUCER_CONSUMER_H */
