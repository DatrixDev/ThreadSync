/*
 * test_thread_pool.c - Module 10: exactly-once execution, non-blocking
 * submission, wait with timeout, failure accounting, graceful and immediate
 * shutdown.
 */
#include "test_framework.h"

#include "pool_demo.h"
#include "sync_utils.h"
#include "thread_pool.h"

static atomic_int g_exec[2000];

static int count_task(void *arg, uint64_t tag, const ts_worker_info_t *w)
{
    (void)arg;
    (void)w;
    atomic_fetch_add(&g_exec[tag], 1);
    return 0;
}

static int failing_task(void *arg, uint64_t tag, const ts_worker_info_t *w)
{
    (void)arg;
    (void)w;
    return tag % 2 == 0 ? 0 : EIO; /* odd tags fail */
}

typedef struct {
    ts_gate_t started, release;
} task_gates_t;

static int gated_task(void *arg, uint64_t tag, const ts_worker_info_t *w)
{
    (void)tag;
    (void)w;
    task_gates_t *g = arg;
    ts_gate_open(&g->started);
    ts_gate_wait(&g->release); /* blocks the worker until the gate opens */
    return 0;
}

static void test_exactly_once(void)
{
    TF_SECTION("1000 tasks on 4 workers: each runs exactly once");
    for (int i = 0; i < 2000; i++)
        atomic_init(&g_exec[i], 0);
    ts_pool_config_t cfg = { 4, 8, "TWorker", NULL, NULL };
    ts_thread_pool_t *pool = NULL;
    TF_CHECK(pool_create(&pool, &cfg) == 0, "pool created");
    int submitted = 0;
    for (int i = 0; i < 1000; i++)
        if (pool_submit(pool, count_task, NULL, (uint64_t)i, true) == 0)
            submitted++;
    TF_CHECK(submitted == 1000, "1000 blocking submits accepted");
    TF_CHECK(pool_wait_idle(pool, 20000) == 0, "pool_wait_idle returns before the timeout");
    int once = 0;
    for (int i = 0; i < 1000; i++)
        once += atomic_load(&g_exec[i]) == 1;
    TF_CHECK(once == 1000, "every task executed exactly once (%d)", once);
    ts_pool_snapshot_t s;
    pool_snapshot(pool, &s);
    TF_CHECK(s.completed == 1000 && s.failed == 0, "snapshot: 1000 completed, 0 failed");
    uint64_t per_worker = 0;
    for (int i = 0; i < s.workers; i++)
        per_worker += s.worker[i].tasks_done;
    TF_CHECK(per_worker == 1000, "per-worker counters add up to 1000");
    TF_CHECK(s.queue.high_water <= 8, "queue high-water %zu <= capacity 8", s.queue.high_water);
    pool_shutdown(pool, POOL_SHUTDOWN_GRACEFUL);
    TF_CHECK(pool_submit(pool, count_task, NULL, 1, true) == ECANCELED,
             "submit after shutdown returns ECANCELED");
    pool_destroy(pool);
}

static void test_nonblocking_and_timeout(void)
{
    TF_SECTION("non-blocking submit (EAGAIN) and wait timeout");
    task_gates_t gate;
    TS_PT_CHECK(ts_gate_init(&gate.started));
    TS_PT_CHECK(ts_gate_init(&gate.release));
    ts_pool_config_t cfg = { 1, 2, "TWorker", NULL, NULL };
    ts_thread_pool_t *pool = NULL;
    pool_create(&pool, &cfg);
    pool_submit(pool, gated_task, &gate, 1, true); /* occupies the only worker */
    ts_gate_wait(&gate.started);
    TF_CHECK(pool_shutdown(pool, (pool_shutdown_mode_t)99) == EINVAL, "invalid shutdown mode rejected");
    int r2 = pool_submit(pool, gated_task, &gate, 2, false);
    int r3 = pool_submit(pool, gated_task, &gate, 3, false);
    int r4 = pool_submit(pool, gated_task, &gate, 4, false);
    TF_CHECK(r2 == 0 && r3 == 0, "two tasks fill the queue (capacity 2)");
    TF_CHECK(r4 == EAGAIN, "third non-blocking submit returns EAGAIN");
    TF_CHECK(pool_wait_idle(pool, 100) == ETIMEDOUT, "wait_idle(100 ms) times out while blocked");
    ts_gate_open(&gate.release);
    TF_CHECK(pool_wait_idle(pool, 10000) == 0, "after the gate opens the pool becomes idle");
    pool_shutdown(pool, POOL_SHUTDOWN_GRACEFUL);
    pool_destroy(pool);
    ts_gate_destroy(&gate.started);
    ts_gate_destroy(&gate.release);
}

static void test_failures(void)
{
    TF_SECTION("task failures are counted, workers survive");
    ts_pool_config_t cfg = { 3, 4, "TWorker", NULL, NULL };
    ts_thread_pool_t *pool = NULL;
    pool_create(&pool, &cfg);
    for (int i = 0; i < 100; i++)
        pool_submit(pool, failing_task, NULL, (uint64_t)i, true);
    pool_wait_idle(pool, 10000);
    ts_pool_snapshot_t s;
    pool_snapshot(pool, &s);
    TF_CHECK(s.completed == 50 && s.failed == 50, "50 completed / 50 failed (got %llu / %llu)",
             (unsigned long long)s.completed, (unsigned long long)s.failed);
    pool_destroy(pool); /* destroy performs a graceful shutdown when needed */
}

static atomic_int g_discarded;

static void on_discard(void *arg, uint64_t tag, void *ctx)
{
    (void)arg;
    (void)tag;
    (void)ctx;
    atomic_fetch_add(&g_discarded, 1);
}

static void *shutdown_immediate(void *p)
{
    TS_PT_CHECK(pool_shutdown(p, POOL_SHUTDOWN_IMMEDIATE));
    return NULL;
}

static void *shutdown_graceful(void *p)
{
    TS_PT_CHECK(pool_shutdown(p, POOL_SHUTDOWN_GRACEFUL));
    return NULL;
}

static void *submit_blocked(void *p)
{
    int rc = pool_submit(p, count_task, NULL, 10, true);
    return rc == ECANCELED ? NULL : p;
}

static void test_concurrent_shutdown(bool immediate)
{
    TF_SECTION(immediate ? "concurrent immediate shutdown" : "concurrent graceful shutdown");
    task_gates_t gate;
    TS_PT_CHECK(ts_gate_init(&gate.started));
    TS_PT_CHECK(ts_gate_init(&gate.release));
    atomic_init(&g_discarded, 0);
    ts_pool_config_t cfg = { 1, 4, "TWorker", on_discard, NULL };
    ts_thread_pool_t *pool = NULL;
    pool_create(&pool, &cfg);
    pool_submit(pool, gated_task, &gate, 1, true);
    ts_gate_wait(&gate.started);
    for (int i = 2; i <= 5; i++)
        pool_submit(pool, gated_task, &gate, (uint64_t)i, true);
    enum { PRODUCERS = 4 };
    pthread_t producers[PRODUCERS], owner, follower;
    for (int i = 0; i < PRODUCERS; i++)
        TS_PT_CHECK(pthread_create(&producers[i], NULL, submit_blocked, pool));
    ts_pool_snapshot_t snap;
    do {
        pool_snapshot(pool, &snap);
    } while (snap.queue.producer_waits < PRODUCERS);
    TS_PT_CHECK(pthread_create(&owner, NULL, immediate ? shutdown_immediate : shutdown_graceful, pool));
    for (int i = 0; i < PRODUCERS; i++) {
        void *unexpected;
        TS_PT_CHECK(pthread_join(producers[i], &unexpected));
        TF_CHECK(unexpected == NULL, "producer %d returned ECANCELED", i);
    }
    TS_PT_CHECK(pthread_create(&follower, NULL, immediate ? shutdown_graceful : shutdown_immediate, pool));
    TF_CHECK(pool_wait_idle(pool, 10) == ETIMEDOUT, "running task keeps pool busy during shutdown");
    ts_gate_open(&gate.release);
    TS_PT_CHECK(pthread_join(owner, NULL));
    TS_PT_CHECK(pthread_join(follower, NULL));
    ts_pool_snapshot_t s;
    pool_snapshot(pool, &s);
    TF_CHECK(s.submitted == 5 && s.rejected == PRODUCERS, "all reservations settled");
    TF_CHECK(s.completed == (immediate ? 1u : 5u), "the running task completed (%llu)", (unsigned long long)s.completed);
    TF_CHECK(s.discarded == (immediate ? 4u : 0u) && atomic_load(&g_discarded) == (immediate ? 4 : 0),
             "first shutdown mode determines discard count");
    TF_CHECK(s.worker[0].state == POOL_WORKER_STOPPED, "worker stopped and joined");
    pool_destroy(pool);
    ts_gate_destroy(&gate.started);
    ts_gate_destroy(&gate.release);
}

static void test_pool_demo(void)
{
    TF_SECTION("pool demo module (blocking and non-blocking)");
    for (int nb = 0; nb < 2; nb++) {
        pdemo_config_t cfg = { 3, 4, 90, PDEMO_MIXED, 1, nb != 0 };
        pdemo_result_t *res = calloc(1, sizeof *res);
        int rc = pdemo_run(&cfg, res);
        TF_CHECK(rc == 0 && res->ok, "%s submit: %llu tasks exactly once, results verified",
                 nb ? "non-blocking" : "blocking", (unsigned long long)res->executed_once);
        free(res);
    }
}

int main(void)
{
    tf_begin("test_thread_pool", 90);
    TF_CHECK(pool_create(NULL, NULL) == EINVAL, "missing pool output rejected");
    test_exactly_once();
    test_nonblocking_and_timeout();
    test_failures();
    test_concurrent_shutdown(true);
    test_concurrent_shutdown(false);
    test_pool_demo();
    return tf_end();
}
