/*
 * task_queue.h - Thread-safe bounded task queue (Module 10).
 *
 * A circular queue protected by one mutex and two condition variables:
 *   not_empty - consumers (worker threads) wait here while the queue is empty;
 *   not_full  - producers (submitters) wait here while the queue is full.
 * Waiting threads sleep inside pthread_cond_wait(): there is no polling and
 * no busy waiting. tq_close() wakes everybody: producers then fail with
 * TQ_CLOSED, consumers keep draining the remaining items and receive
 * TQ_CLOSED only once the queue is empty (graceful shutdown semantics).
 */
#ifndef TS_TASK_QUEUE_H
#define TS_TASK_QUEUE_H

#include "circular_queue.h"
#include "common.h"

struct ts_worker_info;

/* A task is a function pointer plus an opaque argument and a numeric tag. */
typedef int (*ts_task_fn)(void *arg, uint64_t tag, const struct ts_worker_info *worker);

typedef struct {
    ts_task_fn fn;
    void      *arg;
    uint64_t   tag;
    uint64_t   enqueue_ns;   /* set by tq_push(): used for waiting time */
} ts_task_item_t;

typedef enum {
    TQ_OK = 0,
    TQ_FULL,      /* non-blocking push on a full queue  */
    TQ_EMPTY,     /* non-blocking pop on an empty queue */
    TQ_CLOSED     /* queue closed (and empty for pop)   */
} tq_status_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  not_empty;
    pthread_cond_t  not_full;
    ts_cqueue_t     ring;
    bool            closed;
    uint64_t        total_pushed;
    uint64_t        total_popped;
    size_t          high_water;
    uint64_t        producer_waits;  /* pushes that had to block */
    uint64_t        consumer_waits;  /* pops that had to block   */
} ts_task_queue_t;

typedef struct {
    size_t   count;
    size_t   capacity;
    size_t   high_water;
    uint64_t pushed;
    uint64_t popped;
    uint64_t producer_waits;
    uint64_t consumer_waits;
    bool     closed;
    int      peek_count;                     /* first items, head first */
    uint64_t peek_tags[TS_MONITOR_MAX_CELLS];
} tq_stats_t;

int         tq_init(ts_task_queue_t *q, size_t capacity);
void        tq_destroy(ts_task_queue_t *q);
tq_status_t tq_push(ts_task_queue_t *q, const ts_task_item_t *item, bool block);
tq_status_t tq_pop(ts_task_queue_t *q, ts_task_item_t *out, bool block);
void        tq_close(ts_task_queue_t *q);
size_t      tq_size(ts_task_queue_t *q);
void        tq_get_stats(ts_task_queue_t *q, tq_stats_t *out);

#endif /* TS_TASK_QUEUE_H */
