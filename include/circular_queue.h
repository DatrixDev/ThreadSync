/*
 * circular_queue.h - Fixed-capacity circular queue (ring buffer) of
 * fixed-size elements.
 *
 * This data structure is intentionally NOT thread-safe: it is the plain
 * algorithmic core reused by the bounded buffer of the Producer-Consumer
 * module and by the thread pool task queue, which add the synchronization
 * (mutex + condition variables or semaphores) around it.
 *
 *   head  -> index of the oldest element (next to pop)
 *   tail  -> index where the next element will be pushed
 *   count -> number of stored elements (distinguishes full from empty)
 */
#ifndef TS_CIRCULAR_QUEUE_H
#define TS_CIRCULAR_QUEUE_H

#include "common.h"

typedef struct {
    unsigned char *data;
    size_t         elem_size;
    size_t         capacity;
    size_t         head;
    size_t         tail;
    size_t         count;
} ts_cqueue_t;

int    cq_init(ts_cqueue_t *q, size_t capacity, size_t elem_size);
void   cq_destroy(ts_cqueue_t *q);
void   cq_clear(ts_cqueue_t *q);
bool   cq_is_empty(const ts_cqueue_t *q);
bool   cq_is_full(const ts_cqueue_t *q);
size_t cq_count(const ts_cqueue_t *q);
size_t cq_capacity(const ts_cqueue_t *q);
int    cq_push(ts_cqueue_t *q, const void *elem);   /* 0 or EAGAIN when full  */
int    cq_pop(ts_cqueue_t *q, void *out);           /* 0 or EAGAIN when empty */
int    cq_peek(const ts_cqueue_t *q, size_t index_from_head, void *out); /* 0/ERANGE */

#endif /* TS_CIRCULAR_QUEUE_H */
