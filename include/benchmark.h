/*
 * benchmark.h - Module 12: Performance Benchmark.
 *
 * Suites: single vs multi-thread compute (array sum, prime counting), counter
 * synchronization (mutex vs C11 atomic), thread pool vs thread-per-task, and
 * producer-consumer throughput. Each configuration is executed once as a
 * warm-up and then `runs` times; mean/min/max/stddev are computed from the
 * measured runs only. Input generation, logging and UI updates are outside
 * the timed region. Results are exported to CSV. No number is ever invented:
 * every value in a row comes from a measurement taken during that run.
 */
#ifndef TS_BENCHMARK_H
#define TS_BENCHMARK_H

#include "common.h"
#include "report.h"

enum {
    BENCH_SUITE_COMPUTE  = 1 << 0,
    BENCH_SUITE_SYNC     = 1 << 1,
    BENCH_SUITE_POOL     = 1 << 2,
    BENCH_SUITE_PRODCONS = 1 << 3,
    BENCH_SUITE_ALL      = 0x0F
};

typedef struct {
    int      runs;
    int      warmup;
    int      thread_counts[TS_BENCH_MAX_THREAD_COUNTS];
    int      thread_count_n;
    unsigned suites;
    long     array_size;
    long     prime_limit;
    long     counter_ops;
    long     pool_tasks;
    long     pc_items;
    char     csv_path[256];   /* empty: results/benchmark_<timestamp>.csv */
    bool     write_csv;
} bench_config_t;

typedef struct {
    char     suite[20];
    char     variant[20];
    int      threads;
    char     workload[48];
    int      runs;
    double   mean_ms;
    double   min_ms;
    double   max_ms;
    double   stddev_ms;
    double   throughput;
    char     throughput_unit[12];
    double   speedup;
    double   efficiency;
    uint64_t completed;
    uint64_t failed;
    double   avg_wait_us;
    uint64_t contention;
    bool     verified;
} bench_row_t;

typedef struct {
    int         count;
    bench_row_t rows[TS_BENCH_MAX_ROWS];
    char        csv_path[256];
    bool        csv_written;
    bool        cancelled;
    uint64_t    total_ns;
    int         cpu_count;
} bench_result_t;

void bench_default_config(bench_config_t *cfg, bool quick);
int  bench_validate(const bench_config_t *cfg, char *err, size_t errlen);
int  bench_parse_thread_list(const char *text, bench_config_t *cfg, char *err, size_t errlen);
int  bench_run(const bench_config_t *cfg, bench_result_t *res);
int  bench_write_csv(const bench_result_t *res, const char *path);
void bench_report(const bench_config_t *cfg, const bench_result_t *res, ts_report_t *rep);

#endif /* TS_BENCHMARK_H */
