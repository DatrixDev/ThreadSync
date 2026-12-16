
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
int    cq_push(ts_cqueue_t *q, const void *elem);   
int    cq_pop(ts_cqueue_t *q, void *out);           
int    cq_peek(const ts_cqueue_t *q, size_t index_from_head, void *out); 

#endif 
