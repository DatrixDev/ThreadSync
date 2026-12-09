/*
 * parallel_compute.c - Module 2: Single-thread vs Multi-thread.
 *
 * Data decomposition: the work units [0, total) are split among the threads.
 *   STATIC : thread i gets the contiguous range [total*i/n, total*(i+1)/n).
 *   DYNAMIC: threads repeatedly grab the next chunk with atomic_fetch_add();
 *            better load balance when units have different costs (testing a
 *            large number for primality costs more than a small one).
 * Each thread writes only its own result slot and the creator combines the
 * partial results after pthread_join(), so no mutex is needed: join provides
 * the required happens-before ordering.
 */
#include "parallel_compute.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "workloads.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Compute"

struct pcomp_data {
    pcomp_workload_t workload;
    uint64_t         units;        /* number of work units                 */
    size_t           block_bytes;  /* PCOMP_BLOCKS: bytes per block         */
    uint32_t        *array;        /* PCOMP_ARRAY_SUM input                 */
    uint8_t         *blocks;       /* PCOMP_BLOCKS input (units*block_bytes) */
};

static const char *const WORKLOAD_NAMES[] = { "array-sum", "prime-count", "block-checksum" };

const char *pcomp_workload_name(pcomp_workload_t workload)
{
    if ((int)workload < 0 || workload >= PCOMP_WORKLOAD_COUNT)
        return "?";
    return WORKLOAD_NAMES[workload];
}

int pcomp_prepare(pcomp_workload_t workload, long size, int block_kb, pcomp_data_t **out)
{
    if (out == NULL)
        return EINVAL;
    *out = NULL;
    if (size < 1)
        return EINVAL;
    pcomp_data_t *d = calloc(1, sizeof *d);
    if (d == NULL)
        return ENOMEM;
    d->workload = workload;
    d->units = (uint64_t)size;
    switch (workload) {
    case PCOMP_ARRAY_SUM:
        if ((uint64_t)size > SIZE_MAX / sizeof *d->array) {
            free(d);
            return EOVERFLOW;
        }
        d->array = malloc((size_t)size * sizeof *d->array);
        if (d->array == NULL) {
            free(d);
            return ENOMEM;
        }
        ts_fill_array_u32(d->array, (size_t)size, 20241208ULL);
        break;
    case PCOMP_PRIME_COUNT:
        break; /* numbers 1..size are generated on the fly */
    case PCOMP_BLOCKS: {
        if (block_kb < 1)
            block_kb = 1;
        if ((uint64_t)block_kb * 1024U > SIZE_MAX) {
            free(d);
            return EOVERFLOW;
        }
        d->block_bytes = (size_t)block_kb * 1024U;
        if ((uint64_t)size > (uint64_t)SIZE_MAX / d->block_bytes) {
            free(d);
            return EOVERFLOW;
        }
        d->blocks = malloc((size_t)size * d->block_bytes);
        if (d->blocks == NULL) {
            free(d);
            return ENOMEM;
        }
        for (long b = 0; b < size; b++)
            ts_block_generate(d->blocks + (size_t)b * d->block_bytes, d->block_bytes,
                              (uint64_t)b + 1);
        break;
    }
    default:
        free(d);
        return EINVAL;
    }
    *out = d;
    return 0;
}

void pcomp_free(pcomp_data_t *data)
{
    if (data == NULL)
        return;
    free(data->array);
    free(data->blocks);
    free(data);
}

uint64_t pcomp_work_units(const pcomp_data_t *data) { return data->units; }

/* Processes work units [begin, end). Pure function of the input data. */
static uint64_t kernel(const pcomp_data_t *d, uint64_t begin, uint64_t end)
{
    switch (d->workload) {
    case PCOMP_ARRAY_SUM:
        return ts_sum_u32(d->array, (size_t)begin, (size_t)end);
    case PCOMP_PRIME_COUNT:
        return end > begin ? ts_count_primes(begin + 1, end) : 0; /* numbers begin+1..end */
    case PCOMP_BLOCKS: {
        uint64_t acc = 0;
        for (uint64_t b = begin; b < end; b++)
            acc += ts_crc32(d->blocks + (size_t)b * d->block_bytes, d->block_bytes);
        return acc;
    }
    default:
        return 0;
    }
}

typedef struct {
    const pcomp_data_t   *data;
    int                   index;
    int                   threads;
    pcomp_schedule_t      schedule;
    atomic_uint_fast64_t *next_unit;
    uint64_t              chunk;
    int                   monitor_id;
    uint64_t              value;    /* written only by this thread */
    uint64_t              items;
    uint64_t              elapsed_ns;
} pcomp_worker_t;

static void *pcomp_worker(void *p)
{
    pcomp_worker_t *w = p;
    uint64_t t0 = ts_now_ns();
    uint64_t total = w->data->units;
    monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "%s %s",
                      pcomp_workload_name(w->data->workload),
                      w->schedule == PCOMP_STATIC ? "static chunk" : "dynamic chunks");
    if (w->schedule == PCOMP_STATIC) {
        uint64_t begin = total * (uint64_t)w->index / (uint64_t)w->threads;
        uint64_t end = total * (uint64_t)(w->index + 1) / (uint64_t)w->threads;
        w->value = kernel(w->data, begin, end);
        w->items = end - begin;
    } else {
        for (;;) {
            uint64_t begin = atomic_fetch_add(w->next_unit, w->chunk);
            if (begin >= total)
                break;
            uint64_t end = begin + w->chunk < total ? begin + w->chunk : total;
            w->value += kernel(w->data, begin, end);
            w->items += end - begin;
        }
    }
    w->elapsed_ns = ts_now_ns() - t0;
    monitor_add_ops(w->monitor_id, w->items);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "%llu units in %.2f ms",
                      (unsigned long long)w->items, ts_ns_to_ms(w->elapsed_ns));
    return NULL;
}

int pcomp_execute(const pcomp_data_t *data, int threads, pcomp_schedule_t schedule,
                  uint64_t *value_out, uint64_t *elapsed_ns_out,
                  pcomp_thread_stat_t *per_thread, const int *monitor_ids)
{
    if (threads < 0 || threads > TS_MAX_DEMO_THREADS)
        return EINVAL;
    if (threads == 0) {
        /* Single-thread baseline: the calling thread does all the work. */
        uint64_t t0 = ts_now_ns();
        uint64_t v = kernel(data, 0, data->units);
        *elapsed_ns_out = ts_now_ns() - t0;
        *value_out = v;
        return 0;
    }

    pthread_t tids[TS_MAX_DEMO_THREADS];
    pcomp_worker_t workers[TS_MAX_DEMO_THREADS];
    atomic_uint_fast64_t next_unit;
    atomic_init(&next_unit, 0);
    uint64_t chunk = data->units / ((uint64_t)threads * 16U);
    if (chunk == 0)
        chunk = 1;

    uint64_t t0 = ts_now_ns();
    int created = 0;
    int rc = 0;
    for (int i = 0; i < threads; i++) {
        pcomp_worker_t *w = &workers[i];
        memset(w, 0, sizeof *w);
        w->data = data;
        w->index = i;
        w->threads = threads;
        w->schedule = schedule;
        w->next_unit = &next_unit;
        w->chunk = chunk;
        w->monitor_id = monitor_ids != NULL ? monitor_ids[i] : -1;
        rc = pthread_create(&tids[i], NULL, pcomp_worker, w);
        if (rc != 0)
            break;
        created++;
    }
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    uint64_t elapsed = ts_now_ns() - t0;
    if (rc != 0) {
        LOG_ERROR(MOD, "pthread_create failed after %d threads (error %d)", created, rc);
        return rc; /* the result would be incomplete: report the error */
    }

    uint64_t total = 0;
    for (int i = 0; i < threads; i++) {
        total += workers[i].value; /* combine partial results after join */
        if (per_thread != NULL) {
            per_thread[i].items = workers[i].items;
            per_thread[i].elapsed_ns = workers[i].elapsed_ns;
        }
    }
    *value_out = total;
    *elapsed_ns_out = elapsed;
    return 0;
}

void pcomp_default_config(pcomp_config_t *cfg)
{
    cfg->workload = PCOMP_PRIME_COUNT;
    cfg->size = 2000000;
    cfg->threads = 4;
    cfg->runs = 3;
    cfg->schedule = PCOMP_DYNAMIC;
    cfg->block_kb = 64;
}

int pcomp_validate(const pcomp_config_t *cfg, char *err, size_t errlen)
{
    if ((int)cfg->workload < 0 || cfg->workload >= PCOMP_WORKLOAD_COUNT) {
        snprintf(err, errlen, "unknown workload");
        return EINVAL;
    }
    if (cfg->threads < 1 || cfg->threads > TS_MAX_DEMO_THREADS) {
        snprintf(err, errlen, "threads must be in [1, %d]", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->runs < 1 || cfg->runs > 50) {
        snprintf(err, errlen, "runs must be in [1, 50]");
        return EINVAL;
    }
    if (cfg->size < 1000 || cfg->size > 50000000L) {
        snprintf(err, errlen, "size must be in [1000, 50000000]");
        return EINVAL;
    }
    if (cfg->workload == PCOMP_BLOCKS) {
        if (cfg->block_kb < 1 || cfg->block_kb > 1024) {
            snprintf(err, errlen, "block size must be in [1, 1024] KB");
            return EINVAL;
        }
        if ((uint64_t)cfg->size * (uint64_t)cfg->block_kb > 256ULL * 1024ULL) {
            snprintf(err, errlen, "blocks * block_kb must not exceed 256 MB");
            return EINVAL;
        }
    }
    return 0;
}

int pcomp_run(const pcomp_config_t *cfg, pcomp_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (pcomp_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->workload = cfg->workload;
    res->threads = cfg->threads;
    res->runs = cfg->runs;

    monitor_set_status("preparing input data (not timed)");
    uint64_t p0 = ts_now_ns();
    pcomp_data_t *data = NULL;
    int rc = pcomp_prepare(cfg->workload, cfg->size, cfg->block_kb, &data);
    if (rc != 0) {
        LOG_ERROR(MOD, "cannot prepare input data (error %d)", rc);
        return rc;
    }
    res->prepare_ms = ts_ns_to_ms(ts_now_ns() - p0);
    res->work_units = pcomp_work_units(data);

    int ids[TS_MAX_DEMO_THREADS];
    for (int i = 0; i < cfg->threads; i++)
        ids[i] = monitor_register("compute", "Compute-%02d", i + 1);

    monitor_set_progress(0, (uint64_t)cfg->runs * 2);
    double s_sum = 0, m_sum = 0;
    res->single_min_ms = res->multi_min_ms = 1e300;
    res->match = true;
    LOG_INFO(MOD, "%s, %llu units, %d threads, %d runs", pcomp_workload_name(cfg->workload),
             (unsigned long long)res->work_units, cfg->threads, cfg->runs);

    for (int r = 0; r < cfg->runs && !ts_cancel_requested(); r++) {
        monitor_set_status("single-thread run %d/%d", r + 1, cfg->runs);
        uint64_t value = 0, ns = 0;
        rc = pcomp_execute(data, 0, cfg->schedule, &value, &ns, NULL, NULL);
        if (rc != 0)
            break;
        double ms = ts_ns_to_ms(ns);
        s_sum += ms;
        if (ms < res->single_min_ms) res->single_min_ms = ms;
        if (ms > res->single_max_ms) res->single_max_ms = ms;
        if (r == 0)
            res->single_value = value;
        else if (value != res->single_value)
            res->match = false;
        monitor_add_progress(1);
        LOG_INFO(MOD, "single-thread run %d: %.3f ms (result %llu)", r + 1, ms,
                 (unsigned long long)value);
    }
    int done_multi = 0;
    for (int r = 0; r < cfg->runs && rc == 0 && !ts_cancel_requested(); r++) {
        monitor_set_status("multi-thread run %d/%d (%d threads)", r + 1, cfg->runs, cfg->threads);
        uint64_t value = 0, ns = 0;
        rc = pcomp_execute(data, cfg->threads, cfg->schedule, &value, &ns, res->per_thread, ids);
        if (rc != 0)
            break;
        double ms = ts_ns_to_ms(ns);
        m_sum += ms;
        done_multi++;
        if (ms < res->multi_min_ms) res->multi_min_ms = ms;
        if (ms > res->multi_max_ms) res->multi_max_ms = ms;
        if (r == 0)
            res->multi_value = value;
        if (value != res->single_value)
            res->match = false;
        monitor_add_progress(1);
        LOG_INFO(MOD, "multi-thread run %d: %.3f ms (result %llu)", r + 1, ms,
                 (unsigned long long)value);
    }
    pcomp_free(data);
    res->cancelled = ts_cancel_requested() || done_multi < cfg->runs;
    if (rc != 0)
        return rc;
    if (done_multi > 0) {
        res->single_mean_ms = s_sum / cfg->runs;
        res->multi_mean_ms = m_sum / done_multi;
        res->speedup = res->multi_mean_ms > 0 ? res->single_mean_ms / res->multi_mean_ms : 0;
        res->efficiency = res->speedup / cfg->threads;
    }
    monitor_set_status("finished: speedup %.2fx", res->speedup);
    return 0;
}

void pcomp_report(const pcomp_config_t *cfg, const pcomp_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Cau hinh");
    report_kv(rep, "Cong viec", "%s", pcomp_workload_name(cfg->workload));
    report_kv(rep, "Don vi cong viec", "%llu", (unsigned long long)res->work_units);
    report_kv(rep, "So thread da luong", "%d", cfg->threads);
    report_kv(rep, "Cach phan chia", "%s", cfg->schedule == PCOMP_STATIC ? "static" : "dynamic");
    report_kv(rep, "So lan do moi che do", "%d", cfg->runs);
    report_kv(rep, "CPU dang hoat dong", "%d", ts_cpu_count());
    report_kv(rep, "Thoi gian chuan bi du lieu", "%.2f ms", res->prepare_ms);

    if (res->cancelled) {
        report_line(rep, RPT_WARN, "Run cancelled: results are incomplete");
        return;
    }
    report_header(rep, "Ket qua");
    report_kv(rep, "Ket qua don luong", "%llu", (unsigned long long)res->single_value);
    report_kv(rep, "Ket qua da luong", "%llu", (unsigned long long)res->multi_value);
    report_check(rep, res->match, "single-thread and multi-thread results are identical");

    report_header(rep, "Thoi gian (CLOCK_MONOTONIC)");
    report_line(rep, RPT_TABLE_HEAD, "%-14s %12s %12s %12s", "MODE", "MEAN ms", "MIN ms",
                "MAX ms");
    report_line(rep, RPT_TABLE_ROW, "%-14s %12.3f %12.3f %12.3f", "single-thread",
                res->single_mean_ms, res->single_min_ms, res->single_max_ms);
    char label[24];
    snprintf(label, sizeof label, "%d threads", cfg->threads);
    report_line(rep, RPT_TABLE_ROW, "%-14s %12.3f %12.3f %12.3f", label, res->multi_mean_ms,
                res->multi_min_ms, res->multi_max_ms);
    report_kv(rep, "Toc do tang (T1 / Tn)", "%.3f", res->speedup);
    report_kv(rep, "Hieu suat (toc do / n)", "%.1f %%", res->efficiency * 100.0);
    if (res->speedup < 1.0)
        report_line(rep, RPT_WARN, "Multi-threading was slower here: thread creation, "
                                   "memory bandwidth or too few CPUs dominate.");
    if (cfg->threads > ts_cpu_count())
        report_line(rep, RPT_NOTE, "More threads than CPUs: threads time-share the CPUs, so "
                                   "speedup is bounded by the CPU count.");

    report_header(rep, "Can bang tai (lan da luong cuoi)");
    report_line(rep, RPT_TABLE_HEAD, "%-10s %14s %12s", "THREAD", "UNITS", "TIME ms");
    for (int i = 0; i < cfg->threads; i++)
        report_line(rep, RPT_TABLE_ROW, "Compute-%02d %14llu %12.3f", i + 1,
                    (unsigned long long)res->per_thread[i].items,
                    ts_ns_to_ms(res->per_thread[i].elapsed_ns));
    report_line(rep, RPT_NOTE, "Partial results are combined after pthread_join(): no shared "
                               "variable is written concurrently, so no lock is needed.");
}
