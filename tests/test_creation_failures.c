#include "test_framework.h"
#include "benchmark.h"
#include "deadlock.h"
#include "thread_pool.h"

/* Only the controller calls pthread_create in the instrumented modules. */
static int creates_before_failure;

int test_create(pthread_t *tid, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    if (creates_before_failure-- == 0)
        return EAGAIN;
    return pthread_create(tid, attr, fn, arg);
}

int main(void)
{
    tf_begin("test_creation_failures", 30);
    ts_pool_config_t pool_cfg = { 4, 2, "Fault", NULL, NULL };
    for (int n = 0; n < pool_cfg.workers; n++) {
        ts_thread_pool_t *pool = NULL;
        creates_before_failure = n;
        TF_CHECK(pool_create(&pool, &pool_cfg) == EAGAIN && !pool,
                 "creation failure after %d workers closes queue and joins workers", n);
    }
    dl_config_t cfg;
    dl_default_config(&cfg);
    cfg.strategy = DL_DETECT;
    cfg.hold_ms = 0;
    dl_result_t result;
    for (int n = 0; n <= cfg.threads; n++) {
        creates_before_failure = n;
        TF_CHECK(dl_run(&cfg, &result) == EAGAIN,
                 "watchdog / philosopher creation failure at position %d returns", n);
    }
    creates_before_failure = 1;
    TF_CHECK(dl_child_main(0) != 0, "child joins its first thread when second creation fails");
    bench_config_t bench;
    bench_default_config(&bench, true);
    bench.suites = BENCH_SUITE_COMPUTE;
    bench.warmup = 0;
    bench.write_csv = false;
    creates_before_failure = 0;
    bench_result_t *rows = calloc(1, sizeof *rows);
    TF_CHECK(rows && bench_run(&bench, rows) == EAGAIN,
             "benchmark propagates worker creation failure");
    free(rows);
    return tf_end();
}
