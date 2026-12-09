/*
 * test_task_queue.c - circular buffer and bounded blocking task queue:
 * FIFO order, capacity limits, no lost / duplicated items under concurrency,
 * and close() waking every blocked producer and consumer.
 */
#include "test_framework.h"

#include "circular_queue.h"
#include "task_queue.h"

static void test_circular_queue(void)
{
    TF_SECTION("circular queue (single thread)");
    ts_cqueue_t q;
    TF_CHECK(cq_init(&q, 0, sizeof(int)) == EINVAL, "capacity 0 rejected");
    TF_CHECK(cq_init(&q, 4, sizeof(int)) == 0, "init capacity 4");
    int v, ok = 1;
    for (int i = 1; i <= 4; i++)
        ok &= cq_push(&q, &i) == 0;
    TF_CHECK(ok && cq_is_full(&q) && cq_count(&q) == 4, "4 pushes fill the queue");
    v = 5;
    TF_CHECK(cq_push(&q, &v) == EAGAIN, "push on a full queue returns EAGAIN");
    TF_CHECK(cq_peek(&q, 0, &v) == 0 && v == 1, "peek(0) is the oldest item");
    TF_CHECK(cq_peek(&q, 4, &v) == ERANGE, "peek past the end returns ERANGE");
    cq_pop(&q, &v);
    TF_CHECK(v == 1, "FIFO: first pop returns 1");
    v = 5;
    cq_push(&q, &v); /* wraps around the end of the array */
    int order[4], good = 1;
    for (int i = 0; i < 4; i++) {
        cq_pop(&q, &order[i]);
        good &= order[i] == i + 2;
    }
    TF_CHECK(good, "wrap-around keeps FIFO order 2,3,4,5");
    TF_CHECK(cq_pop(&q, &v) == EAGAIN && cq_is_empty(&q), "pop on empty returns EAGAIN");
    cq_destroy(&q);
}

static int dummy_task(void *arg, uint64_t tag, const struct ts_worker_info *w)
{
    (void)arg;
    (void)tag;
    (void)w;
    return 0;
}

static void test_queue_nonblocking(void)
{
    TF_SECTION("task queue: non-blocking push/pop");
    ts_task_queue_t q;
    TF_CHECK(tq_init(&q, 3) == 0, "init capacity 3");
    ts_task_item_t it = { dummy_task, NULL, 0, 0 };
    int pushed = 0;
    for (int i = 0; i < 5; i++) {
        it.tag = (uint64_t)i + 1;
        if (tq_push(&q, &it, false) == TQ_OK)
            pushed++;
    }
    TF_CHECK(pushed == 3, "only 3 of 5 non-blocking pushes succeed (TQ_FULL)");
    ts_task_item_t out;
    int got = 0, fifo = 1;
    while (tq_pop(&q, &out, false) == TQ_OK) {
        got++;
        fifo &= out.tag == (uint64_t)got;
        TF_CHECK(out.enqueue_ns > 0, "item %d carries its enqueue time", got);
    }
    TF_CHECK(got == 3 && fifo, "3 items popped in FIFO order");
    TF_CHECK(tq_pop(&q, &out, false) == TQ_EMPTY, "pop on empty returns TQ_EMPTY");
    tq_stats_t st;
    tq_get_stats(&q, &st);
    TF_CHECK(st.pushed == 3 && st.popped == 3 && st.high_water == 3, "statistics consistent");
    tq_destroy(&q);
}

#define PRODUCERS 4
#define CONSUMERS 4
#define PER_PRODUCER 5000

typedef struct {
    ts_task_queue_t *q;
    int              index;
    atomic_int      *seen;
    long             count;
} qarg_t;

static void *producer(void *p)
{
    qarg_t *a = p;
    ts_task_item_t it = { dummy_task, NULL, 0, 0 };
    for (int i = 0; i < PER_PRODUCER; i++) {
        it.tag = (uint64_t)(a->index * PER_PRODUCER + i);
        if (tq_push(a->q, &it, true) != TQ_OK)
            break;
        a->count++;
    }
    return NULL;
}

static void *consumer(void *p)
{
    qarg_t *a = p;
    ts_task_item_t it;
    while (tq_pop(a->q, &it, true) == TQ_OK) {
        atomic_fetch_add(&a->seen[it.tag], 1);
        a->count++;
    }
    return NULL;
}

static void test_queue_concurrent(void)
{
    TF_SECTION("task queue: 4 producers x 4 consumers, capacity 8");
    ts_task_queue_t q;
    tq_init(&q, 8);
    static atomic_int seen[PRODUCERS * PER_PRODUCER];
    for (int i = 0; i < PRODUCERS * PER_PRODUCER; i++)
        atomic_init(&seen[i], 0);
    pthread_t pt[PRODUCERS], ct[CONSUMERS];
    qarg_t pa[PRODUCERS], ca[CONSUMERS];
    for (int i = 0; i < CONSUMERS; i++) {
        ca[i] = (qarg_t){ &q, i, seen, 0 };
        pthread_create(&ct[i], NULL, consumer, &ca[i]);
    }
    for (int i = 0; i < PRODUCERS; i++) {
        pa[i] = (qarg_t){ &q, i, seen, 0 };
        pthread_create(&pt[i], NULL, producer, &pa[i]);
    }
    for (int i = 0; i < PRODUCERS; i++)
        pthread_join(pt[i], NULL);
    tq_close(&q); /* consumers drain the rest, then see TQ_CLOSED */
    long consumed = 0;
    for (int i = 0; i < CONSUMERS; i++) {
        pthread_join(ct[i], NULL);
        consumed += ca[i].count;
    }
    int lost = 0, dup = 0;
    for (int i = 0; i < PRODUCERS * PER_PRODUCER; i++) {
        int s = atomic_load(&seen[i]);
        if (s == 0) lost++;
        if (s > 1) dup++;
    }
    tq_stats_t st;
    tq_get_stats(&q, &st);
    TF_CHECK(consumed == PRODUCERS * PER_PRODUCER, "%ld items consumed", consumed);
    TF_CHECK(lost == 0, "no item lost");
    TF_CHECK(dup == 0, "no item consumed twice");
    TF_CHECK(st.high_water <= 8, "queue never exceeded capacity (high-water %zu)", st.high_water);
    TF_CHECK(st.producer_waits > 0 || st.consumer_waits > 0,
             "blocking actually happened (producer waits %llu, consumer waits %llu)",
             (unsigned long long)st.producer_waits, (unsigned long long)st.consumer_waits);
    tq_destroy(&q);
}

typedef struct {
    ts_task_queue_t *q;
    tq_status_t      result;
    bool             push;
} blocker_t;

static void *blocker(void *p)
{
    blocker_t *b = p;
    ts_task_item_t it = { dummy_task, NULL, 99, 0 };
    b->result = b->push ? tq_push(b->q, &it, true) : tq_pop(b->q, &it, true);
    return NULL;
}

static void test_queue_close_wakes(void)
{
    TF_SECTION("tq_close wakes blocked threads (no hang on shutdown)");
    ts_task_queue_t q;
    tq_init(&q, 1);
    pthread_t t;
    blocker_t b = { &q, TQ_OK, false };
    pthread_create(&t, NULL, blocker, &b); /* blocks: queue empty */
    ts_sleep_ms(50);
    tq_close(&q);
    pthread_join(t, NULL);
    TF_CHECK(b.result == TQ_CLOSED, "consumer blocked on an empty queue returns TQ_CLOSED");
    tq_destroy(&q);

    tq_init(&q, 1);
    ts_task_item_t it = { dummy_task, NULL, 1, 0 };
    tq_push(&q, &it, true); /* now full */
    blocker_t p = { &q, TQ_OK, true };
    pthread_create(&t, NULL, blocker, &p); /* blocks: queue full */
    ts_sleep_ms(50);
    tq_close(&q);
    pthread_join(t, NULL);
    TF_CHECK(p.result == TQ_CLOSED, "producer blocked on a full queue returns TQ_CLOSED");
    ts_task_item_t out;
    TF_CHECK(tq_pop(&q, &out, true) == TQ_OK && out.tag == 1,
             "items already queued can still be drained after close");
    TF_CHECK(tq_pop(&q, &out, true) == TQ_CLOSED, "then pop reports TQ_CLOSED");
    tq_destroy(&q);
}

int main(void)
{
    tf_begin("test_task_queue", 60);
    test_circular_queue();
    test_queue_nonblocking();
    test_queue_concurrent();
    test_queue_close_wakes();
    return tf_end();
}
