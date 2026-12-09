/*
 * test_thread_manager.c - Modules 1 and 2: thread lifecycle and parallel
 * computation (single vs multi-thread must give identical results).
 */
#include "test_framework.h"

#include "parallel_compute.h"
#include "thread_manager.h"

static void test_thread_lifecycle(void)
{
    TF_SECTION("thread create / join / detach / process comparison");
    thrmgr_config_t cfg;
    thrmgr_default_config(&cfg);
    cfg.thread_count = 6;
    cfg.iterations = 20000;
    cfg.step_delay_ms = 0;
    thrmgr_result_t *res = calloc(1, sizeof *res);
    int rc = thrmgr_run(&cfg, res);
    TF_CHECK(rc == 0, "thrmgr_run returns 0");
    TF_CHECK(res->created == 6 && res->joined == 6, "6 threads created and joined (%d/%d)",
             res->created, res->joined);
    TF_CHECK(res->sums_ok && res->total_sum == res->expected_total,
             "results returned through pthread_join are correct (%llu)",
             (unsigned long long)res->total_sum);
    TF_CHECK(res->same_pid, "all threads report the same process id");
    TF_CHECK(res->active_at_end == 0, "no thread still active at the end");
    TF_CHECK(res->detach_ran && res->detach_completed && res->detach_value == res->detach_expected,
             "detached thread completed and signalled its result");
    TF_CHECK(res->thread_probe_after == 999, "a thread's write is visible to main (shared memory)");
    if (res->process_supported) {
        TF_CHECK(res->process_ran && res->process_probe_child == 999 &&
                     res->process_probe_parent != 999,
                 "fork child's write is NOT visible to the parent (separate memory)");
    } else {
        printf("  [SKIP] fork() not available on this host (process comparison)\n");
    }
    for (int i = 0; i < res->created; i++)
        if (res->threads[i].life != THR_LIFE_JOINED) {
            TF_CHECK(false, "thread %d ended in state JOINED", i + 1);
            break;
        }
    free(res);
}

static void test_thread_validation(void)
{
    TF_SECTION("input validation");
    char err[128];
    thrmgr_config_t cfg;
    thrmgr_default_config(&cfg);
    cfg.thread_count = 0;
    TF_CHECK(thrmgr_validate(&cfg, err, sizeof err) == EINVAL, "0 threads rejected: %s", err);
    cfg.thread_count = TS_MAX_DEMO_THREADS + 1;
    TF_CHECK(thrmgr_validate(&cfg, err, sizeof err) == EINVAL, "%d threads rejected",
             TS_MAX_DEMO_THREADS + 1);
    cfg.thread_count = 2;
    cfg.iterations = -5;
    TF_CHECK(thrmgr_validate(&cfg, err, sizeof err) == EINVAL, "negative iterations rejected");
}

static void test_parallel_compute(void)
{
    TF_SECTION("single vs multi-thread: identical results");
    static const struct {
        pcomp_workload_t wl;
        long             size;
    } W[] = { { PCOMP_ARRAY_SUM, 300000 }, { PCOMP_PRIME_COUNT, 60000 }, { PCOMP_BLOCKS, 1000 } };
    for (size_t w = 0; w < TS_ARRAY_LEN(W); w++) {
        for (int sched = 0; sched < 2; sched++) {
            pcomp_config_t cfg = { W[w].wl, W[w].size, 4, 1, (pcomp_schedule_t)sched, 4 };
            pcomp_result_t *res = calloc(1, sizeof *res);
            int rc = pcomp_run(&cfg, res);
            TF_CHECK(rc == 0 && res->match, "%s (%s): single %llu == multi %llu",
                     pcomp_workload_name(W[w].wl), sched ? "dynamic" : "static",
                     (unsigned long long)res->single_value, (unsigned long long)res->multi_value);
            uint64_t items = 0;
            for (int t = 0; t < res->threads; t++)
                items += res->per_thread[t].items;
            TF_CHECK(items == res->work_units, "%s: threads processed every work unit once "
                     "(%llu/%llu)", pcomp_workload_name(W[w].wl), (unsigned long long)items,
                     (unsigned long long)res->work_units);
            free(res);
        }
    }

    pcomp_data_t *data = NULL;
    TF_CHECK(pcomp_prepare(PCOMP_PRIME_COUNT, 10000, 4, &data) == 0, "prepare prime data");
    uint64_t v0 = 0, v7 = 0, ns = 0;
    pcomp_execute(data, 0, PCOMP_STATIC, &v0, &ns, NULL, NULL);
    pcomp_execute(data, 7, PCOMP_DYNAMIC, &v7, &ns, NULL, NULL);
    TF_CHECK(v0 == 1229 && v7 == 1229, "pi(10000) = 1229 inline and with 7 threads (%llu, %llu)",
             (unsigned long long)v0, (unsigned long long)v7);
    pcomp_free(data);

    char err[128];
    pcomp_config_t bad = { PCOMP_ARRAY_SUM, 10, 4, 1, PCOMP_STATIC, 4 };
    TF_CHECK(pcomp_validate(&bad, err, sizeof err) == EINVAL, "too small size rejected");
}

int main(void)
{
    tf_begin("test_thread_manager", 120);
    test_thread_validation();
    test_thread_lifecycle();
    test_parallel_compute();
    return tf_end();
}
