/*
 * test_synchronization.c - Modules 3-9: race condition, mutex, semaphore,
 * condition variable, producer-consumer, reader-writer, deadlock, plus the
 * lock-order checker and the timed barrier.
 *
 * Nondeterministic effects (how many updates a race loses) are never
 * asserted; only properties that must hold for a correct program are.
 */
#include "test_framework.h"
#include "runtime.h"

#include "condition_demo.h"
#include "deadlock.h"
#include "lock_order.h"
#include "mutex_demo.h"
#include "producer_consumer.h"
#include "race_condition.h"
#include "reader_writer.h"
#include "semaphore_demo.h"
#include "sync_utils.h"

static void test_race(void)
{
    TF_SECTION("race condition: synchronized versions are exact");
    static const race_scenario_t SC[] = { RACE_COUNTER, RACE_INVENTORY, RACE_BANK };
    static const race_mode_t MD[] = { RACE_MODE_MUTEX, RACE_MODE_ATOMIC };
    for (size_t s = 0; s < TS_ARRAY_LEN(SC); s++) {
        for (size_t m = 0; m < TS_ARRAY_LEN(MD); m++) {
            race_config_t cfg = { SC[s], MD[m], 4, 20000, 64 };
            race_result_t *res = calloc(1, sizeof *res);
            int rc = race_run(&cfg, res);
            TF_CHECK(rc == 0 && res->count == 1 && res->runs[0].consistent &&
                         res->runs[0].actual == res->runs[0].expected,
                     "%s / %s: expected %lld, actual %lld", race_scenario_name(SC[s]),
                     race_mode_name(MD[m]), res->runs[0].expected, res->runs[0].actual);
            free(res);
        }
    }
    race_config_t cfg = { RACE_COUNTER, RACE_MODE_LOADSTORE, 4, 20000, 16 };
    race_result_t *res = calloc(1, sizeof *res);
    int rc = race_run(&cfg, res);
    TF_CHECK(rc == 0 && res->runs[0].actual <= res->runs[0].expected,
             "load/store version terminates and never over-counts (lost %lld updates)",
             res->runs[0].lost);
    free(res);
    char err[128];
    race_config_t bad = { RACE_BANK, RACE_MODE_UNSAFE_UB, 4, 10, 0 };
    TF_CHECK(race_validate(&bad, err, sizeof err) == EINVAL,
             "unsafe UB experiment refused outside the counter scenario");
}

static void test_mutex(void)
{
    TF_SECTION("mutex: at most one thread in the critical section");
    static const mtx_mode_t MODES[] = { MTX_MODE_LOCK, MTX_MODE_TRYLOCK };
    for (size_t i = 0; i < TS_ARRAY_LEN(MODES); i++) {
        mtx_config_t cfg = { 4, 60, 200, 100, MODES[i] };
        mtx_result_t *res = calloc(1, sizeof *res);
        int rc = mtx_run(&cfg, res);
        mtx_run_t *r = &res->runs[0];
        TF_CHECK(rc == 0 && r->max_occupancy == 1 && r->actual == r->expected,
                 "%s: max occupancy %d, counter %ld/%ld", mtx_mode_name(MODES[i]),
                 r->max_occupancy, r->actual, r->expected);
        free(res);
    }
}

static void test_semaphore(void)
{
    TF_SECTION("semaphore: resource limit respected");
    char msg[128];
    TF_CHECK(semdemo_self_test(msg, sizeof msg) == 0, "self-test: %s", msg);
    semdemo_config_t cfg = { 8, 3, 4, 5, 2 };
    semdemo_result_t *res = calloc(1, sizeof *res);
    int rc = semdemo_run(&cfg, res);
    TF_CHECK(rc == 0 && res->limit_respected && res->max_concurrent <= 3,
             "never more than 3 holders (max %d)", res->max_concurrent);
    TF_CHECK(res->slot_errors == 0, "a free slot always existed after sem_wait");
    TF_CHECK(res->acquisitions == res->expected_acquisitions, "%ld/%ld acquisitions",
             res->acquisitions, res->expected_acquisitions);
    free(res);
}

static void test_cond_deadline(void)
{
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    for (int use_default = 0; use_default <= 1; ++use_default) {
        pthread_cond_t cv;
        clockid_t clock_id = CLOCK_REALTIME;
        int rc = use_default ? pthread_cond_init(&cv, NULL) : ts_cond_init_clock(&cv, &clock_id);
        TF_CHECK(rc == 0, "initialize condition variable (default clock: %d)", use_default);
        if (rc != 0)
            continue;
        ts_lock(&mutex);
        struct timespec deadline, end;
        ts_deadline_after(clock_id, 30 * TS_NS_PER_MS, &deadline);
        do {
            rc = ts_cond_wait_until(&cv, &mutex, clock_id, &deadline);
        } while (rc == 0);
        int read_rc = clock_gettime(clock_id, &end);
        TF_CHECK(rc == ETIMEDOUT && read_rc == 0 &&
                 (end.tv_sec > deadline.tv_sec ||
                  (end.tv_sec == deadline.tv_sec && end.tv_nsec >= deadline.tv_nsec)),
                 "timeout reached the absolute deadline on clock %d", (int)clock_id);
        ts_unlock(&mutex);
        pthread_cond_destroy(&cv);
    }
    pthread_mutex_destroy(&mutex);
}

static void test_condvar(void)
{
    TF_SECTION("condition variable: signal, broadcast, timeout, spurious wakeups");
    cvdemo_config_t cfg = { 3, 6, 120, 2, 5 };
    cvdemo_result_t *res = calloc(1, sizeof *res);
    int rc = cvdemo_run(&cfg, res);
    TF_CHECK(rc == 0 && res->phase_errors == 0, "no phase error (%d)", res->phase_errors);
    TF_CHECK(res->tickets_taken == res->tickets_sent, "signal: %d/%d tickets taken",
             res->tickets_taken, res->tickets_sent);
    TF_CHECK(res->broadcast_woken == res->broadcast_waiters, "broadcast woke %d/%d waiters",
             res->broadcast_woken, res->broadcast_waiters);
    TF_CHECK(res->timeout_expired && res->timeout_measured_ns >= res->timeout_requested_ns,
             "timedwait expired (measured %.1f ms for %.1f ms)",
             ts_ns_to_ms(res->timeout_measured_ns), ts_ns_to_ms(res->timeout_requested_ns));
    TF_CHECK(res->signalled_before_deadline, "a signalled timed waiter woke before its deadline");
    TF_CHECK(res->predicate_always_true_on_exit,
             "while-loop: predicate true every time a wait returned to the caller");
    free(res);
}

static void test_prodcons(void)
{
    TF_SECTION("producer-consumer: nothing lost or duplicated");
    for (int s = 0; s < 2; s++) {
        pc_config_t cfg = { 3, 2, 4, 3000, 0, 0, (pc_sync_t)s };
        pc_result_t *res = calloc(1, sizeof *res);
        int rc = pc_run(&cfg, res);
        TF_CHECK(rc == 0 && res->ok && res->consumed == 3000 && res->lost == 0 &&
                     res->duplicates == 0 && res->max_fill <= 4,
                 "%s: produced %ld consumed %ld lost %ld dup %ld max fill %d",
                 pc_sync_name((pc_sync_t)s), res->produced, res->consumed, res->lost,
                 res->duplicates, res->max_fill);
        free(res);
    }
}

static void test_rwlock(void)
{
    TF_SECTION("reader-writer: exclusion and data invariant");
    rw_config_t cfg = { 4, 2, 20, 300, 400, 100, RW_LOCK_COMPARE };
    rw_result_t *res = calloc(1, sizeof *res);
    int rc = rw_run(&cfg, res);
    TF_CHECK(rc == 0 && res->count == 2, "rwlock and mutex runs executed");
    for (int i = 0; i < res->count; i++)
        TF_CHECK(res->runs[i].violations == 0 && res->runs[i].inconsistent_reads == 0 &&
                     res->runs[i].writes == 2L * 20,
                 "%s: 0 violations, 0 inconsistent reads, %ld writes",
                 rw_lock_name(res->runs[i].lock), res->runs[i].writes);
    TF_CHECK(res->runs[1].max_concurrent_readers == 1,
             "plain mutex never allows 2 readers together");
    free(res);
}

static void test_deadlock(void)
{
    TF_SECTION("deadlock: wait-for graph and strategies (watchdog-protected)");
    dl_wfg_t g;
    int cycle[DL_MAX_NODES];
    dl_wfg_init(&g, 4);
    dl_wfg_add_edge(&g, 0, 1);
    dl_wfg_add_edge(&g, 1, 2);
    TF_CHECK(dl_wfg_find_cycle(&g, cycle, DL_MAX_NODES) == 0, "acyclic graph: no cycle");
    dl_wfg_add_edge(&g, 2, 0);
    int len = dl_wfg_find_cycle(&g, cycle, DL_MAX_NODES);
    TF_CHECK(len == 3, "T0->T1->T2->T0 found, length %d", len);

    static const dl_strategy_t ST[] = { DL_DETECT, DL_ORDERING, DL_TRYLOCK, DL_TIMEOUT };
    for (size_t i = 0; i < TS_ARRAY_LEN(ST); i++) {
        dl_config_t cfg = { ST[i], 3, 2, 30, 2000, 60 };
        dl_result_t *res = calloc(1, sizeof *res);
        uint64_t t0 = ts_now_ns();
        int rc = dl_run(&cfg, res);
        double ms = ts_ns_to_ms(ts_now_ns() - t0);
        TF_CHECK(rc == 0 && res->completed_all, "%s: all %ld rounds completed in %.0f ms",
                 dl_strategy_name(ST[i]), res->rounds_expected, ms);
        if (ST[i] == DL_DETECT)
            TF_CHECK(res->detections >= 1 && res->victims >= 1,
                     "detect: cycle found (%s), %d victim(s) recovered", res->cycle_text,
                     res->victims);
        if (ST[i] == DL_ORDERING || ST[i] == DL_TRYLOCK)
            TF_CHECK(res->detections == 0, "%s: no circular wait formed",
                     dl_strategy_name(ST[i]));
        free(res);
    }
    dl_config_t pc = { DL_PROCESS, 2, 1, 50, 500, 100 };
    dl_result_t *pr = calloc(1, sizeof *pr);
    int rc = dl_run(&pc, pr);
    if (pr->process_supported)
        TF_CHECK(rc == 0 && pr->process_ran && pr->deadlock_formed,
                 "real deadlock isolated in a child process and killed by the watchdog");
    else
        printf("  [SKIP] isolated process deadlock needs fork()/exec (not on this host)\n");
    free(pr);
}

static void test_lock_order_and_barrier(void)
{
    TF_SECTION("lock-order checker and timed barrier");
    lock_order_reset_violations();
    lock_order_acquire(TS_RANK_TASK_REGISTRY, "registry");
    lock_order_acquire(TS_RANK_TASK_STATS, "stats");
    lock_order_release(TS_RANK_TASK_STATS);
    lock_order_release(TS_RANK_TASK_REGISTRY);
    TF_CHECK(lock_order_violations() == 0, "registry -> stats is the allowed order");
    lock_order_acquire(TS_RANK_TASK_STATS, "stats");
    lock_order_acquire(TS_RANK_TASK_REGISTRY, "registry"); /* only ranks: no real lock */
    lock_order_release(TS_RANK_TASK_REGISTRY);
    lock_order_release(TS_RANK_TASK_STATS);
    TF_CHECK(lock_order_violations() == 1, "stats -> registry is reported as a violation");
    TF_CHECK(lock_order_depth() == 0, "rank stack empty again");
    lock_order_reset_violations();

    ts_barrier_t b;
    ts_barrier_init(&b, 2);
    uint64_t t0 = ts_now_ns();
    int rc = ts_barrier_wait(&b, 50); /* the second party never arrives */
    TF_CHECK(rc == ETIMEDOUT && ts_ns_to_ms(ts_now_ns() - t0) >= 45,
             "barrier wait with a missing party times out instead of hanging");
    ts_barrier_destroy(&b);
}

int main(void)
{
    char *program[] = { "./threadsync" };
    runtime_init(1, program);
    tf_begin("test_synchronization", 180);
    test_race();
    test_mutex();
    test_semaphore();
    test_cond_deadline();
    test_condvar();
    test_prodcons();
    test_rwlock();
    test_deadlock();
    test_lock_order_and_barrier();
    return tf_end();
}
