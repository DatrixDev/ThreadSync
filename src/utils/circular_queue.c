/*
 * circular_queue.c - Ring buffer of fixed-size elements (not thread-safe).
 */
#include "circular_queue.h"

#include <stdlib.h>

int cq_init(ts_cqueue_t *q, size_t capacity, size_t elem_size)
{
    memset(q, 0, sizeof *q);
    if (capacity == 0 || elem_size == 0)
        return EINVAL;
    if (capacity > SIZE_MAX / elem_size) /* multiplication overflow */
        return EOVERFLOW;
    q->data = calloc(capacity, elem_size);
    if (q->data == NULL)
        return ENOMEM;
    q->capacity = capacity;
    q->elem_size = elem_size;
    return 0;
}

void cq_destroy(ts_cqueue_t *q)
{
    free(q->data);
    memset(q, 0, sizeof *q);
}

void cq_clear(ts_cqueue_t *q)
{
    q->head = q->tail = q->count = 0;
}

bool   cq_is_empty(const ts_cqueue_t *q) { return q->count == 0; }
bool   cq_is_full(const ts_cqueue_t *q) { return q->count == q->capacity; }
size_t cq_count(const ts_cqueue_t *q) { return q->count; }
size_t cq_capacity(const ts_cqueue_t *q) { return q->capacity; }

int cq_push(ts_cqueue_t *q, const void *elem)
{
    if (q->count == q->capacity)
        return EAGAIN;
    memcpy(q->data + q->tail * q->elem_size, elem, q->elem_size);
    q->tail = (q->tail + 1) % q->capacity; /* wrap around */
    q->count++;
    return 0;
}

int cq_pop(ts_cqueue_t *q, void *out)
{
    if (q->count == 0)
        return EAGAIN;
    if (out != NULL)
        memcpy(out, q->data + q->head * q->elem_size, q->elem_size);
    q->head = (q->head + 1) % q->capacity;
    q->count--;
    return 0;
}

int cq_peek(const ts_cqueue_t *q, size_t index_from_head, void *out)
{
    if (index_from_head >= q->count)
        return ERANGE;
    size_t pos = (q->head + index_from_head) % q->capacity;
    memcpy(out, q->data + pos * q->elem_size, q->elem_size);
    return 0;
}
