/*
 * task_queue.c - Bounded, thread-safe task queue (mutex + 2 condvars).
 *
 * Invariants protected by `lock`: the ring contents and indices, `closed`
 * and all statistics. Every wait is a pthread_cond_wait() inside a while loop
 * that re-checks the predicate, so spurious wakeups are harmless.
 */
#include "task_queue.h"

#include "platform.h"
#include "sync_utils.h"

int tq_init(ts_task_queue_t *q, size_t capacity)
{
    memset(q, 0, sizeof *q);
    if (capacity == 0 || capacity > TS_POOL_MAX_QUEUE)
        return EINVAL;
    int rc = cq_init(&q->ring, capacity, sizeof(ts_task_item_t));
    if (rc != 0)
        return rc;
    if ((rc = pthread_mutex_init(&q->lock, NULL)) != 0)
        goto fail_ring;
    if ((rc = pthread_cond_init(&q->not_empty, NULL)) != 0)
        goto fail_mutex;
    if ((rc = pthread_cond_init(&q->not_full, NULL)) != 0)
        goto fail_cond;
    return 0;

fail_cond:
    pthread_cond_destroy(&q->not_empty);
fail_mutex:
    pthread_mutex_destroy(&q->lock);
fail_ring:
    cq_destroy(&q->ring);
    return rc;
}

void tq_destroy(ts_task_queue_t *q)
{
    /* Caller guarantees that no thread uses the queue any more (all workers
     * joined), otherwise destroying a condvar with waiters is undefined. */
    TS_PT_CHECK(pthread_cond_destroy(&q->not_full));
    TS_PT_CHECK(pthread_cond_destroy(&q->not_empty));
    TS_PT_CHECK(pthread_mutex_destroy(&q->lock));
    cq_destroy(&q->ring);
}

tq_status_t tq_push(ts_task_queue_t *q, const ts_task_item_t *item, bool block)
{
    ts_lock(&q->lock);
    if (!q->closed && cq_is_full(&q->ring)) {
        if (!block) {
            ts_unlock(&q->lock);
            return TQ_FULL;
        }
        q->producer_waits++;
        while (!q->closed && cq_is_full(&q->ring)) /* back-pressure */
            ts_cond_wait(&q->not_full, &q->lock);
    }
    if (q->closed) {
        ts_unlock(&q->lock);
        return TQ_CLOSED;
    }
    ts_task_item_t copy = *item;
    copy.enqueue_ns = ts_now_ns();
    cq_push(&q->ring, &copy);
    q->total_pushed++;
    if (cq_count(&q->ring) > q->high_water)
        q->high_water = cq_count(&q->ring);
    ts_cond_signal(&q->not_empty); /* one item -> wake one worker */
    ts_unlock(&q->lock);
    return TQ_OK;
}

tq_status_t tq_pop(ts_task_queue_t *q, ts_task_item_t *out, bool block)
{
    ts_lock(&q->lock);
    if (cq_is_empty(&q->ring) && !q->closed) {
        if (!block) {
            ts_unlock(&q->lock);
            return TQ_EMPTY;
        }
        q->consumer_waits++;
        while (cq_is_empty(&q->ring) && !q->closed) /* sleep, no polling */
            ts_cond_wait(&q->not_empty, &q->lock);
    }
    if (cq_is_empty(&q->ring)) { /* closed and fully drained */
        ts_unlock(&q->lock);
        return TQ_CLOSED;
    }
    cq_pop(&q->ring, out);
    q->total_popped++;
    ts_cond_signal(&q->not_full); /* one slot freed -> wake one producer */
    ts_unlock(&q->lock);
    return TQ_OK;
}

void tq_close(ts_task_queue_t *q)
{
    ts_lock(&q->lock);
    q->closed = true;
    /* Everybody must re-evaluate its predicate: producers fail, consumers
     * drain what is left and then see TQ_CLOSED. */
    ts_cond_broadcast(&q->not_empty);
    ts_cond_broadcast(&q->not_full);
    ts_unlock(&q->lock);
}

size_t tq_size(ts_task_queue_t *q)
{
    ts_lock(&q->lock);
    size_t n = cq_count(&q->ring);
    ts_unlock(&q->lock);
    return n;
}

void tq_get_stats(ts_task_queue_t *q, tq_stats_t *out)
{
    memset(out, 0, sizeof *out);
    ts_lock(&q->lock);
    out->count = cq_count(&q->ring);
    out->capacity = cq_capacity(&q->ring);
    out->high_water = q->high_water;
    out->pushed = q->total_pushed;
    out->popped = q->total_popped;
    out->producer_waits = q->producer_waits;
    out->consumer_waits = q->consumer_waits;
    out->closed = q->closed;
    size_t n = out->count < TS_MONITOR_MAX_CELLS ? out->count : TS_MONITOR_MAX_CELLS;
    for (size_t i = 0; i < n; i++) {
        ts_task_item_t item;
        if (cq_peek(&q->ring, i, &item) == 0)
            out->peek_tags[out->peek_count++] = item.tag;
    }
    ts_unlock(&q->lock);
}
