/*
 * producer_consumer.c - Module 7: Producer-Consumer with a bounded buffer.
 *
 * When does a thread wait?
 *   - a producer waits while the buffer is FULL  (nowhere to put the item);
 *   - a consumer waits while the buffer is EMPTY (nothing to take).
 *
 * Variant CONDVAR: one mutex protects the circular queue; producers sleep on
 *   `not_full`, consumers on `not_empty`. After a push the producer signals
 *   `not_empty`; after a pop the consumer signals `not_full`. Termination:
 *   after all producers are joined the main thread sets producers_done and
 *   broadcasts `not_empty`; consumers drain the buffer and then exit.
 *
 * Variant SEMAPHORE: `empty_slots` (initially capacity) and `full_slots`
 *   (initially 0) count free and used cells; the mutex only protects the
 *   queue indices. Termination: one "poison pill" (item 0) per consumer is
 *   pushed after all real items (FIFO order guarantees they come last).
 *
 * Correctness check: every item id 1..N has an atomic counter incremented by
 * the consumer that processes it. At the end every counter must be exactly
 * 1: 0 would be a lost item, 2 or more a duplicate.
 */
#include "producer_consumer.h"

#include "circular_queue.h"
#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "ProdCons"

typedef struct {
    pc_sync_t       sync;
    ts_cqueue_t     ring;          /* items are `long` ids; 0 = poison pill */
    pthread_mutex_t lock;
    pthread_cond_t  not_full;
    pthread_cond_t  not_empty;
    sem_t           empty_slots;
    sem_t           full_slots;
    bool            producers_done; /* protected by lock (condvar variant) */
    int             max_fill;       /* protected by lock */
    long            total;
    int             produce_us;
    int             consume_us;
    atomic_long     next_item;
    atomic_long     produced;
    atomic_long     consumed;
    atomic_long     duplicates;
    atomic_long     producer_waits;
    atomic_long     consumer_waits;
    atomic_uchar   *seen;
    bool            visual;
} pc_shared_t;

typedef struct {
    pc_shared_t *sh;
    int          index;
    int          monitor_id;
    long         count;
} pc_thread_t;

static const char *const SYNC_NAMES[] = { "mutex+condvar", "mutex+semaphores" };

const char *pc_sync_name(pc_sync_t sync)
{
    if ((int)sync < 0 || sync > PC_SYNC_SEMAPHORE)
        return "?";
    return SYNC_NAMES[sync];
}

void pc_default_config(pc_config_t *cfg)
{
    cfg->producers = 3;
    cfg->consumers = 2;
    cfg->buffer_size = 8;
    cfg->items = 120;
    cfg->produce_us = 20000;
    cfg->consume_us = 35000;
    cfg->sync = PC_SYNC_CONDVAR;
}

int pc_validate(const pc_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->producers < 1 || cfg->producers > 32 || cfg->consumers < 1 || cfg->consumers > 32) {
        snprintf(err, errlen, "producers and consumers must be in [1, 32]");
        return EINVAL;
    }
    if (cfg->buffer_size < 1 || cfg->buffer_size > 4096) {
        snprintf(err, errlen, "buffer size must be in [1, 4096]");
        return EINVAL;
    }
    if (cfg->items < 1 || cfg->items > 5000000L) {
        snprintf(err, errlen, "items must be in [1, 5000000]");
        return EINVAL;
    }
    if (cfg->produce_us < 0 || cfg->produce_us > 1000000 || cfg->consume_us < 0 ||
        cfg->consume_us > 1000000) {
        snprintf(err, errlen, "produce/consume time must be in [0, 1000000] us");
        return EINVAL;
    }
    if ((int)cfg->sync < 0 || cfg->sync > PC_SYNC_SEMAPHORE) {
        snprintf(err, errlen, "unknown synchronization variant");
        return EINVAL;
    }
    return 0;
}

/* Publishes the buffer contents for the TUI (called with sh->lock held). */
static void publish_buffer_locked(pc_shared_t *sh)
{
    if (!sh->visual)
        return;
    long cells[TS_MONITOR_MAX_CELLS];
    size_t cap = cq_capacity(&sh->ring);
    int shown = cap > TS_MONITOR_MAX_CELLS ? TS_MONITOR_MAX_CELLS : (int)cap;
    for (int i = 0; i < shown; i++)
        cells[i] = -1;
    size_t count = cq_count(&sh->ring);
    for (size_t k = 0; k < count; k++) {
        long item;
        size_t pos = (sh->ring.head + k) % cap;
        if (pos < (size_t)shown && cq_peek(&sh->ring, k, &item) == 0)
            cells[pos] = item;
    }
    monitor_set_cells("Bounded buffer (circular queue)", cells, shown, (int)sh->ring.head,
                      (int)sh->ring.tail);
    monitor_set_gauge(0, "Buffer fill", (long)count, (long)cap);
    monitor_set_gauge(1, "Produced", atomic_load(&sh->produced), sh->total);
    monitor_set_gauge(2, "Consumed", atomic_load(&sh->consumed), sh->total);
}

static void note_fill_locked(pc_shared_t *sh)
{
    int fill = (int)cq_count(&sh->ring);
    if (fill > sh->max_fill)
        sh->max_fill = fill;
}

/* ---------------- buffer operations ---------------- */

static void buffer_put(pc_shared_t *sh, pc_thread_t *t, long item)
{
    if (sh->sync == PC_SYNC_CONDVAR) {
        ts_lock(&sh->lock);
        while (cq_is_full(&sh->ring)) {           /* never write into a full buffer */
            atomic_fetch_add(&sh->producer_waits, 1);
            monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "buffer FULL: wait not_full");
            ts_cond_wait(&sh->not_full, &sh->lock);
        }
        cq_push(&sh->ring, &item);
        note_fill_locked(sh);
        publish_buffer_locked(sh);
        ts_cond_signal(&sh->not_empty);           /* a consumer may proceed */
        ts_unlock(&sh->lock);
    } else {
        if (ts_sem_trywait(&sh->empty_slots) != 0) { /* no free slot right now */
            atomic_fetch_add(&sh->producer_waits, 1);
            monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "buffer FULL: sem_wait(empty)");
            ts_sem_wait(&sh->empty_slots);
        }
        ts_lock(&sh->lock);
        cq_push(&sh->ring, &item);
        note_fill_locked(sh);
        publish_buffer_locked(sh);
        ts_unlock(&sh->lock);
        ts_sem_post(&sh->full_slots);
    }
}

/* Returns false when there is nothing more to consume. */
static bool buffer_get(pc_shared_t *sh, pc_thread_t *t, long *item)
{
    if (sh->sync == PC_SYNC_CONDVAR) {
        ts_lock(&sh->lock);
        while (cq_is_empty(&sh->ring) && !sh->producers_done) { /* never read empty */
            atomic_fetch_add(&sh->consumer_waits, 1);
            monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "buffer EMPTY: wait not_empty");
            ts_cond_wait(&sh->not_empty, &sh->lock);
        }
        if (cq_is_empty(&sh->ring)) { /* producers done and buffer drained */
            ts_unlock(&sh->lock);
            return false;
        }
        cq_pop(&sh->ring, item);
        publish_buffer_locked(sh);
        ts_cond_signal(&sh->not_full); /* a producer may proceed */
        ts_unlock(&sh->lock);
        return true;
    }
    if (ts_sem_trywait(&sh->full_slots) != 0) {
        atomic_fetch_add(&sh->consumer_waits, 1);
        monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "buffer EMPTY: sem_wait(full)");
        ts_sem_wait(&sh->full_slots);
    }
    ts_lock(&sh->lock);
    cq_pop(&sh->ring, item);
    publish_buffer_locked(sh);
    ts_unlock(&sh->lock);
    ts_sem_post(&sh->empty_slots);
    return *item != 0; /* item 0 is the poison pill */
}

static void *producer_main(void *p)
{
    pc_thread_t *t = p;
    pc_shared_t *sh = t->sh;
    logger_set_thread_name("Producer-%02d", t->index + 1);
    for (;;) {
        if (ts_cancel_requested())
            break; /* stop creating new items; already claimed ones are delivered */
        long item = atomic_fetch_add(&sh->next_item, 1);
        if (item > sh->total)
            break;
        monitor_set_state(t->monitor_id, TS_THREAD_RUNNING, "producing item #%ld", item);
        if (sh->produce_us > 0)
            ts_pause_us((uint64_t)sh->produce_us);
        buffer_put(sh, t, item);
        atomic_fetch_add(&sh->produced, 1);
        t->count++;
        monitor_add_ops(t->monitor_id, 1);
        LOG_DEBUG(MOD, "put item #%ld", item);
    }
    monitor_set_state(t->monitor_id, TS_THREAD_FINISHED, "produced %ld items", t->count);
    return NULL;
}

static void *consumer_main(void *p)
{
    pc_thread_t *t = p;
    pc_shared_t *sh = t->sh;
    logger_set_thread_name("Consumer-%02d", t->index + 1);
    long item;
    while (buffer_get(sh, t, &item)) {
        if (item < 1 || item > sh->total) {
            atomic_fetch_add(&sh->duplicates, 1); /* corrupted id: count as error */
            continue;
        }
        if (atomic_fetch_add(&sh->seen[item], 1) != 0)
            atomic_fetch_add(&sh->duplicates, 1); /* processed twice */
        atomic_fetch_add(&sh->consumed, 1);
        monitor_add_progress(1);
        t->count++;
        monitor_add_ops(t->monitor_id, 1);
        monitor_set_state(t->monitor_id, TS_THREAD_RUNNING, "processing item #%ld", item);
        LOG_DEBUG(MOD, "got item #%ld", item);
        if (sh->consume_us > 0)
            ts_pause_us((uint64_t)sh->consume_us);
    }
    monitor_set_state(t->monitor_id, TS_THREAD_FINISHED, "consumed %ld items", t->count);
    return NULL;
}

static int shared_init(pc_shared_t *sh, const pc_config_t *cfg)
{
    memset(sh, 0, sizeof *sh);
    int rc = cq_init(&sh->ring, (size_t)cfg->buffer_size, sizeof(long));
    if (rc != 0)
        return rc;
    sh->seen = malloc(((size_t)cfg->items + 1) * sizeof *sh->seen);
    if (sh->seen == NULL) {
        cq_destroy(&sh->ring);
        return ENOMEM;
    }
    for (long i = 0; i <= cfg->items; i++)
        atomic_init(&sh->seen[i], 0);
    TS_PT_CHECK(pthread_mutex_init(&sh->lock, NULL));
    TS_PT_CHECK(pthread_cond_init(&sh->not_full, NULL));
    TS_PT_CHECK(pthread_cond_init(&sh->not_empty, NULL));
    if (cfg->sync == PC_SYNC_SEMAPHORE) {
        bool empty_ready = sem_init(&sh->empty_slots, 0, (unsigned)cfg->buffer_size) == 0;
        if (!empty_ready || sem_init(&sh->full_slots, 0, 0) != 0) {
            rc = errno;
            if (empty_ready)
                sem_destroy(&sh->empty_slots);
            pthread_cond_destroy(&sh->not_empty);
            pthread_cond_destroy(&sh->not_full);
            pthread_mutex_destroy(&sh->lock);
            free(sh->seen);
            cq_destroy(&sh->ring);
            return rc != 0 ? rc : EINVAL;
        }
    }
    sh->sync = cfg->sync;
    sh->total = cfg->items;
    sh->produce_us = cfg->produce_us;
    sh->consume_us = cfg->consume_us;
    sh->visual = monitor_is_enabled();
    atomic_init(&sh->next_item, 1);
    atomic_init(&sh->produced, 0);
    atomic_init(&sh->consumed, 0);
    atomic_init(&sh->duplicates, 0);
    atomic_init(&sh->producer_waits, 0);
    atomic_init(&sh->consumer_waits, 0);
    return 0;
}

static void shared_destroy(pc_shared_t *sh)
{
    if (sh->sync == PC_SYNC_SEMAPHORE) {
        sem_destroy(&sh->empty_slots);
        sem_destroy(&sh->full_slots);
    }
    TS_PT_CHECK(pthread_cond_destroy(&sh->not_empty));
    TS_PT_CHECK(pthread_cond_destroy(&sh->not_full));
    TS_PT_CHECK(pthread_mutex_destroy(&sh->lock));
    free(sh->seen);
    cq_destroy(&sh->ring);
}

int pc_run(const pc_config_t *cfg, pc_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (pc_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->sync = cfg->sync;
    pc_shared_t *sh = malloc(sizeof *sh);
    pc_thread_t *prod = calloc((size_t)cfg->producers, sizeof *prod);
    pc_thread_t *cons = calloc((size_t)cfg->consumers, sizeof *cons);
    pthread_t *ptid = calloc((size_t)cfg->producers, sizeof *ptid);
    pthread_t *ctid = calloc((size_t)cfg->consumers, sizeof *ctid);
    int rc = (sh && prod && cons && ptid && ctid) ? shared_init(sh, cfg) : ENOMEM;
    if (rc != 0) {
        free(sh);
        free(prod);
        free(cons);
        free(ptid);
        free(ctid);
        return rc;
    }
    monitor_set_progress(0, (uint64_t)cfg->items);
    monitor_set_status("%d producers, %d consumers, buffer %d, %s", cfg->producers,
                       cfg->consumers, cfg->buffer_size, pc_sync_name(cfg->sync));
    LOG_INFO(MOD, "%d producers / %d consumers, buffer %d, %ld items, %s", cfg->producers,
             cfg->consumers, cfg->buffer_size, cfg->items, pc_sync_name(cfg->sync));
    ts_lock(&sh->lock);
    publish_buffer_locked(sh);
    ts_unlock(&sh->lock);

    uint64_t t0 = ts_now_ns();
    int cons_created = 0;
    int prod_created = 0;
    for (int i = 0; i < cfg->consumers; i++) {
        cons[i].sh = sh;
        cons[i].index = i;
        cons[i].monitor_id = monitor_register("consumer", "Consumer-%02d", i + 1);
        if ((rc = pthread_create(&ctid[i], NULL, consumer_main, &cons[i])) != 0)
            break;
        cons_created++;
    }
    for (int i = 0; rc == 0 && i < cfg->producers; i++) {
        prod[i].sh = sh;
        prod[i].index = i;
        prod[i].monitor_id = monitor_register("producer", "Producer-%02d", i + 1);
        if ((rc = pthread_create(&ptid[i], NULL, producer_main, &prod[i])) != 0)
            break;
        prod_created++;
    }
    if (rc != 0) {
        LOG_ERROR(MOD, "pthread_create failed (%d): stopping cleanly", rc);
        atomic_store(&sh->next_item, cfg->items + 1); /* no more items will be produced */
    }

    /* 1. wait for every producer */
    for (int i = 0; i < prod_created; i++)
        TS_PT_CHECK(pthread_join(ptid[i], NULL));
    /* 2. tell consumers that no more items will arrive */
    if (cfg->sync == PC_SYNC_CONDVAR) {
        ts_lock(&sh->lock);
        sh->producers_done = true;
        ts_cond_broadcast(&sh->not_empty);
        ts_unlock(&sh->lock);
    } else {
        pc_thread_t main_as_producer = { sh, -1, -1, 0 };
        long pill = 0;
        for (int i = 0; i < cons_created; i++)
            buffer_put(sh, &main_as_producer, pill);
    }
    /* 3. wait for consumers to drain the buffer */
    for (int i = 0; i < cons_created; i++)
        TS_PT_CHECK(pthread_join(ctid[i], NULL));
    res->elapsed_ns = ts_now_ns() - t0;

    res->produced = atomic_load(&sh->produced);
    res->consumed = atomic_load(&sh->consumed);
    res->duplicates = atomic_load(&sh->duplicates);
    res->producer_waits = atomic_load(&sh->producer_waits);
    res->consumer_waits = atomic_load(&sh->consumer_waits);
    res->max_fill = sh->max_fill;
    long highest = atomic_load(&sh->next_item) - 1;
    if (highest > cfg->items)
        highest = cfg->items;
    /* Items are claimed in order 1..highest; every claimed item is produced. */
    for (long id = 1; id <= highest; id++)
        if (atomic_load(&sh->seen[id]) == 0)
            res->lost++;
    for (int i = 0; i < prod_created; i++)
        res->per_producer[i] = prod[i].count;
    for (int i = 0; i < cons_created; i++)
        res->per_consumer[i] = cons[i].count;
    res->throughput = res->elapsed_ns > 0 ? (double)res->consumed * 1e9 / (double)res->elapsed_ns
                                          : 0.0;
    res->cancelled = ts_cancel_requested();
    res->ok = res->lost == 0 && res->duplicates == 0 && res->consumed == res->produced &&
              res->max_fill <= cfg->buffer_size && (res->cancelled || res->produced == cfg->items);
    LOG_INFO(MOD, "produced %ld, consumed %ld, lost %ld, duplicates %ld, %.1f items/s",
             res->produced, res->consumed, res->lost, res->duplicates, res->throughput);
    monitor_set_status("finished");

    shared_destroy(sh);
    free(sh);
    free(prod);
    free(cons);
    free(ptid);
    free(ctid);
    return rc;
}

void pc_report(const pc_config_t *cfg, const pc_result_t *res, ts_report_t *rep)
{
    char buf[48];
    report_header(rep, "Configuration");
    report_kv(rep, "Producers / consumers", "%d / %d", cfg->producers, cfg->consumers);
    report_kv(rep, "Buffer size (circular queue)", "%d", cfg->buffer_size);
    report_kv(rep, "Total items", "%ld", cfg->items);
    report_kv(rep, "Produce / consume time", "%d us / %d us", cfg->produce_us, cfg->consume_us);
    report_kv(rep, "Synchronization", "%s", pc_sync_name(cfg->sync));
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Run cancelled: producers stopped early, buffer drained");

    report_header(rep, "Results");
    report_kv(rep, "Produced / consumed", "%ld / %ld", res->produced, res->consumed);
    report_kv(rep, "Lost / duplicated items", "%ld / %ld", res->lost, res->duplicates);
    report_kv(rep, "Maximum buffer fill", "%d / %d", res->max_fill, cfg->buffer_size);
    report_kv(rep, "Producer waits (buffer full)", "%ld", res->producer_waits);
    report_kv(rep, "Consumer waits (buffer empty)", "%ld", res->consumer_waits);
    report_kv(rep, "Throughput", "%.1f items/s", res->throughput);
    ts_format_duration(res->elapsed_ns, buf, sizeof buf);
    report_kv(rep, "Total time", "%s", buf);
    for (int i = 0; i < cfg->producers; i++)
        report_kv(rep, i == 0 ? "Items per producer" : "", "Producer-%02d: %ld", i + 1,
                  res->per_producer[i]);
    for (int i = 0; i < cfg->consumers; i++)
        report_kv(rep, i == 0 ? "Items per consumer" : "", "Consumer-%02d: %ld", i + 1,
                  res->per_consumer[i]);

    report_header(rep, "Self-checks");
    report_check(rep, res->max_fill <= cfg->buffer_size, "never wrote into a full buffer");
    report_check(rep, res->lost == 0, "no item lost");
    report_check(rep, res->duplicates == 0, "no item processed twice");
    report_check(rep, res->consumed == res->produced, "every produced item was consumed");
    if (!res->cancelled)
        report_check(rep, res->produced == cfg->items, "all %ld items were produced", cfg->items);
    report_check(rep, true, "all threads terminated (joined) - clean shutdown");
    if (cfg->produce_us < cfg->consume_us * cfg->producers / (cfg->consumers > 0 ? cfg->consumers : 1))
        report_line(rep, RPT_NOTE, "Producers are faster than consumers: the buffer fills up "
                                   "and producers wait on 'not full'.");
    else
        report_line(rep, RPT_NOTE, "Consumers keep up with producers: consumers mostly wait on "
                                   "'not empty'.");
}
