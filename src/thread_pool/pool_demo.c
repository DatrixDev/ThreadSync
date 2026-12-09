/*
 * pool_demo.c - Module 10 driver: submit real tasks to the thread pool and
 * verify exactly-once execution and result correctness.
 *
 * Each task writes only into its own slot of the `slots` array and bumps an
 * atomic execution counter, so the verification needs no lock. The slots
 * array is freed only after pool_destroy() has joined every worker.
 */
#include "pool_demo.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "thread_pool.h"
#include "workloads.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "PoolDemo"

typedef struct {
    pdemo_task_type_t type;
    uint64_t          a;
    uint64_t          b;
    uint64_t          result;
    atomic_int        executions;
} pdemo_slot_t;

void pdemo_default_config(pdemo_config_t *cfg)
{
    cfg->workers = 4;
    cfg->queue_capacity = 16;
    cfg->tasks = 200;
    cfg->type = PDEMO_MIXED;
    cfg->work_scale = 10;
    cfg->nonblocking = false;
}

int pdemo_validate(const pdemo_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->workers < 1 || cfg->workers > TS_POOL_MAX_WORKERS) {
        snprintf(err, errlen, "Số luồng xử lý phải từ 1 đến %d", TS_POOL_MAX_WORKERS);
        return EINVAL;
    }
    if (cfg->queue_capacity < 1 || cfg->queue_capacity > 4096) {
        snprintf(err, errlen, "Sức chứa hàng đợi phải từ 1 đến 4096");
        return EINVAL;
    }
    if (cfg->tasks < 1 || cfg->tasks > 100000) {
        snprintf(err, errlen, "Số tác vụ phải từ 1 đến 100000");
        return EINVAL;
    }
    if ((int)cfg->type < 0 || cfg->type > PDEMO_MIXED) {
        snprintf(err, errlen, "Loại tác vụ không hợp lệ");
        return EINVAL;
    }
    if (cfg->work_scale < 1 || cfg->work_scale > 100) {
        snprintf(err, errlen, "Hệ số công việc phải từ 1 đến 100");
        return EINVAL;
    }
    return 0;
}

static uint64_t compute(pdemo_task_type_t type, uint64_t a, uint64_t b)
{
    switch (type) {
    case PDEMO_PRIME:
        return ts_count_primes(a, b);
    case PDEMO_SUM:
        return ts_generated_sum(a, b);
    case PDEMO_CHECKSUM: {
        uint8_t *buf = malloc((size_t)a);
        if (buf == NULL)
            return UINT64_MAX;
        ts_block_generate(buf, (size_t)a, b);
        uint64_t crc = ts_crc32(buf, (size_t)a);
        free(buf);
        return crc;
    }
    default:
        return 0;
    }
}

static int pdemo_task(void *arg, uint64_t tag, const ts_worker_info_t *worker)
{
    pdemo_slot_t *slot = arg;
    TS_UNUSED(worker);
    atomic_fetch_add(&slot->executions, 1);
    slot->result = compute(slot->type, slot->a, slot->b);
    monitor_add_progress(1);
    LOG_DEBUG(MOD, "Tác vụ #%llu đã xong", (unsigned long long)tag);
    return slot->result == UINT64_MAX ? ENOMEM : 0;
}

int pdemo_run(const pdemo_config_t *cfg, pdemo_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (pdemo_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->workers = cfg->workers;
    pdemo_slot_t *slots = calloc((size_t)cfg->tasks, sizeof *slots);
    if (slots == NULL)
        return ENOMEM;
    uint64_t scale = (uint64_t)cfg->work_scale;
    for (int i = 0; i < cfg->tasks; i++) {
        pdemo_slot_t *s = &slots[i];
        s->type = cfg->type == PDEMO_MIXED ? (pdemo_task_type_t)(i % 3) : cfg->type;
        switch (s->type) {
        case PDEMO_PRIME:
            s->a = (uint64_t)i * 1000U * scale + 1;
            s->b = s->a + 2000U * scale;
            break;
        case PDEMO_SUM:
            s->a = 20000U * scale;
            s->b = (uint64_t)i + 1;
            break;
        default:
            s->a = 16384U * scale;
            s->b = (uint64_t)i + 1;
            break;
        }
        atomic_init(&s->executions, 0);
    }

    ts_pool_config_t pcfg = { cfg->workers, (size_t)cfg->queue_capacity, "Luồng xử lý", NULL, NULL };
    ts_thread_pool_t *pool = NULL;
    int rc = pool_create(&pool, &pcfg);
    if (rc != 0) {
        free(slots);
        return rc;
    }
    monitor_set_progress(0, (uint64_t)cfg->tasks);
    monitor_set_status("Đang gửi %d tác vụ (chế độ %s)", cfg->tasks,
                       cfg->nonblocking ? "không chờ" : "có chờ");
    LOG_INFO(MOD, "Gửi %d tác vụ đến %d luồng xử lý (hàng đợi %d)", cfg->tasks, cfg->workers,
             cfg->queue_capacity);

    uint64_t t0 = ts_now_ns();
    int submitted = 0;
    for (int i = 0; i < cfg->tasks; i++) {
        if (ts_cancel_requested())
            break;
        if (cfg->nonblocking) {
            /* Non-blocking submission: EAGAIN means "Hàng đợi đầy, thử lại sau". */
            while ((rc = pool_submit(pool, pdemo_task, &slots[i], (uint64_t)i + 1, false)) ==
                   EAGAIN) {
                res->submit_retries++;
                ts_sleep_us(200);
                if (ts_cancel_requested())
                    break;
            }
        } else {
            rc = pool_submit(pool, pdemo_task, &slots[i], (uint64_t)i + 1, true);
        }
        if (rc != 0)
            break;
        submitted++;
        ts_pool_snapshot_t snap;
        if ((i & 7) == 0) {
            pool_snapshot(pool, &snap);
            long cells[TS_MONITOR_MAX_CELLS];
            int shown = (int)(snap.queue.capacity < TS_MONITOR_MAX_CELLS ? snap.queue.capacity
                                                                         : TS_MONITOR_MAX_CELLS);
            for (int c = 0; c < shown; c++)
                cells[c] = c < snap.queue.peek_count ? (long)snap.queue.peek_tags[c] : -1;
            monitor_set_cells("Hàng đợi tác vụ (đầu hàng trước)", cells, shown, 0, snap.queue.peek_count);
            monitor_set_gauge(0, "Độ dài hàng đợi", (long)snap.queue.count, (long)snap.queue.capacity);
            monitor_set_gauge(1, "Luồng đang bận", snap.busy, snap.workers);
            monitor_set_gauge(2, "Hoàn tất", (long)snap.completed, cfg->tasks);
        }
    }
    monitor_set_status("Đang chờ mọi tác vụ hoàn tất (pool_wait_idle)");
    pool_wait_idle(pool, -1);
    res->total_ms = ts_ns_to_ms(ts_now_ns() - t0);

    ts_pool_snapshot_t snap;
    pool_snapshot(pool, &snap);
    pool_shutdown(pool, POOL_SHUTDOWN_GRACEFUL);
    pool_snapshot(pool, &snap);
    pool_destroy(pool); /* all workers joined: slots may now be read and freed */

    res->submitted = snap.submitted;
    res->completed = snap.completed;
    res->failed = snap.failed;
    res->producer_waits = snap.queue.producer_waits;
    res->consumer_waits = snap.queue.consumer_waits;
    res->high_water = snap.queue.high_water;
    uint64_t finished = snap.completed + snap.failed;
    res->avg_wait_ms = finished ? ts_ns_to_ms(snap.wait_ns_total) / (double)finished : 0;
    res->max_wait_ms = ts_ns_to_ms(snap.wait_ns_max);
    res->avg_exec_ms = finished ? ts_ns_to_ms(snap.exec_ns_total) / (double)finished : 0;
    res->throughput = res->total_ms > 0 ? (double)finished * 1000.0 / res->total_ms : 0;
    for (int i = 0; i < snap.workers; i++)
        res->per_worker[i] = snap.worker[i].tasks_done + snap.worker[i].tasks_failed;

    for (int i = 0; i < submitted; i++) {
        int ex = atomic_load(&slots[i].executions);
        if (ex == 1)
            res->executed_once++;
        else if (ex == 0)
            res->missing++;
        else
            res->duplicates++;
        /* Re-compute sequentially to verify the concurrent result. */
        if (ex >= 1 && compute(slots[i].type, slots[i].a, slots[i].b) != slots[i].result)
            res->wrong_results++;
    }
    res->cancelled = ts_cancel_requested() || submitted < cfg->tasks;
    res->ok = res->missing == 0 && res->duplicates == 0 && res->wrong_results == 0 &&
              res->failed == 0 && res->executed_once == (uint64_t)submitted;
    LOG_INFO(MOD, "%llu tác vụ hoàn tất trong %.1f ms (%.1f tác vụ/s)",
             (unsigned long long)res->completed, res->total_ms, res->throughput);
    monitor_set_status("Hoàn tất");
    free(slots);
    return 0;
}

void pdemo_report(const pdemo_config_t *cfg, const pdemo_result_t *res, ts_report_t *rep)
{
    static const char *const TYPES[] = { "prime", "sum", "checksum", "mixed" };
    report_header(rep, "Cấu hình");
    report_kv(rep, "Số luồng xử lý", "%d", cfg->workers);
    report_kv(rep, "Sức chứa hàng đợi", "%d", cfg->queue_capacity);
    report_kv(rep, "Tác vụ / loại / khối lượng", "%d / %s / %d", cfg->tasks, TYPES[cfg->type],
              cfg->work_scale);
    report_kv(rep, "Gửi tác vụ", "%s", cfg->nonblocking ? "Không chờ (thử lại khi gặp EAGAIN)"
                                                        : "Chờ đến khi hàng đợi có chỗ");
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Đã hủy trước khi gửi hết tác vụ");

    report_header(rep, "Kết quả");
    report_kv(rep, "Đã gửi / hoàn tất / thất bại", "%llu / %llu / %llu",
              (unsigned long long)res->submitted, (unsigned long long)res->completed,
              (unsigned long long)res->failed);
    report_kv(rep, "Tổng thời gian", "%.2f ms", res->total_ms);
    report_kv(rep, "Thông lượng", "%.1f tác vụ/s", res->throughput);
    report_kv(rep, "Thời gian chờ trung bình / lớn nhất", "%.3f ms / %.3f ms", res->avg_wait_ms,
              res->max_wait_ms);
    report_kv(rep, "Thời gian xử lý trung bình", "%.3f ms", res->avg_exec_ms);
    report_kv(rep, "Mức hàng đợi cao nhất", "%zu / %d", res->high_water, cfg->queue_capacity);
    report_kv(rep, "Số lần bên gửi chờ hàng đợi có chỗ", "%llu", (unsigned long long)res->producer_waits);
    report_kv(rep, "Số lần luồng xử lý chờ tác vụ", "%llu", (unsigned long long)res->consumer_waits);
    if (cfg->nonblocking)
        report_kv(rep, "Số lần thử lại sau EAGAIN", "%llu", (unsigned long long)res->submit_retries);
    for (int i = 0; i < res->workers; i++)
        report_kv(rep, i == 0 ? "Số tác vụ mỗi luồng" : "", "Luồng-%02d: %llu", i + 1,
                  (unsigned long long)res->per_worker[i]);

    report_header(rep, "Tự kiểm tra");
    report_check(rep, res->missing == 0, "Không mất tác vụ (thiếu %llu)",
                 (unsigned long long)res->missing);
    report_check(rep, res->duplicates == 0, "Mỗi tác vụ chỉ chạy một lần");
    report_check(rep, res->wrong_results == 0, "Mọi kết quả đều khớp với phép tính tuần tự");
    report_check(rep, res->high_water <= (size_t)cfg->queue_capacity,
                 "Hàng đợi luôn nằm trong giới hạn");
    report_check(rep, true, "Đã thu hồi các luồng trước khi giải phóng dữ liệu tác vụ");
    report_line(rep, RPT_NOTE, "Luồng rảnh chờ trong pthread_cond_wait() đến khi hàng đợi có dữ liệu, tránh dùng CPU để kiểm tra liên tục.");
}
