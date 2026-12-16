
#ifndef TS_TASK_QUEUE_H
#define TS_TASK_QUEUE_H

#include "circular_queue.h"
#include "common.h"

struct ts_worker_info;


typedef int (*ts_task_fn)(void *arg, uint64_t tag, const struct ts_worker_info *worker);

typedef struct {
    ts_task_fn fn;
    void      *arg;
    uint64_t   tag;
    uint64_t   enqueue_ns;   
} ts_task_item_t;

typedef enum {
    TQ_OK = 0,
    TQ_FULL,      
    TQ_EMPTY,     
    TQ_CLOSED     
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
    uint64_t        producer_waits;  
    uint64_t        consumer_waits;  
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
    int      peek_count;                     
    uint64_t peek_tags[TS_MONITOR_MAX_CELLS];
} tq_stats_t;

int         tq_init(ts_task_queue_t *q, size_t capacity);
void        tq_destroy(ts_task_queue_t *q);
tq_status_t tq_push(ts_task_queue_t *q, const ts_task_item_t *item, bool block);
tq_status_t tq_pop(ts_task_queue_t *q, ts_task_item_t *out, bool block);
void        tq_close(ts_task_queue_t *q);
size_t      tq_size(ts_task_queue_t *q);
void        tq_get_stats(ts_task_queue_t *q, tq_stats_t *out);

#endif 
