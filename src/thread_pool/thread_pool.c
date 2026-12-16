
#include "thread_pool.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Pool"

typedef struct {
    struct ts_thread_pool *pool;
    ts_worker_info_t       info;
} worker_ctx_t;

struct ts_thread_pool {
    pthread_t      *threads;
    worker_ctx_t   *ctx;
    int             nthreads;
    ts_task_queue_t queue;

    pthread_mutex_t state_lock;
    pthread_cond_t  idle_cv;
    clockid_t       idle_clock;
    bool            accepting;
    bool            stopped;
    uint64_t        submitted;
    uint64_t        completed;
    uint64_t        failed;
    uint64_t        discarded;
    uint64_t        rejected;
    uint64_t        wait_ns_total;
    uint64_t        wait_ns_max;
    uint64_t        exec_ns_total;
    uint64_t        created_ns;
    ts_pool_worker_stats_t stats[TS_POOL_MAX_WORKERS];

    atomic_bool     discard_mode;   
    ts_discard_fn   on_discard;
    void           *discard_ctx;
};

static const char *const WORKER_STATE_NAMES[] = { "KHỞI TẠO", "RẢNH", "BẬN", "ĐÃ DỪNG" };

const char *pool_worker_state_name(pool_worker_state_t state)
{
    if ((int)state < 0 || state > POOL_WORKER_STOPPED)
        return "?";
    return WORKER_STATE_NAMES[state];
}

static bool idle_locked(const ts_thread_pool_t *pool)
{
    return pool->completed + pool->failed + pool->discarded == pool->submitted;
}

static void *worker_main(void *p)
{
    worker_ctx_t *ctx = p;
    ts_thread_pool_t *pool = ctx->pool;
    int idx = ctx->info.index;
    logger_set_thread_name("%s", ctx->info.name);
    LOG_DEBUG(MOD, "Luồng xử lý đã bắt đầu");

    for (;;) {
        ts_lock(&pool->state_lock);
        pool->stats[idx].state = POOL_WORKER_IDLE;
        pool->stats[idx].current_tag = 0;
        ts_unlock(&pool->state_lock);
        monitor_set_state(ctx->info.monitor_id, TS_THREAD_WAITING, "Đang chờ tác vụ");

        ts_task_item_t item;
        
        if (tq_pop(&pool->queue, &item, true) == TQ_CLOSED)
            break; 

        uint64_t start = ts_now_ns();
        uint64_t waited = start - item.enqueue_ns;

        if (atomic_load(&pool->discard_mode)) {
            if (pool->on_discard != NULL)
                pool->on_discard(item.arg, item.tag, pool->discard_ctx);
            ts_lock(&pool->state_lock);
            pool->discarded++;
            if (idle_locked(pool))
                ts_cond_broadcast(&pool->idle_cv);
            ts_unlock(&pool->state_lock);
            continue;
        }

        ts_lock(&pool->state_lock);
        pool->stats[idx].state = POOL_WORKER_BUSY;
        pool->stats[idx].current_tag = item.tag;
        pool->wait_ns_total += waited;
        if (waited > pool->wait_ns_max)
            pool->wait_ns_max = waited;
        ts_unlock(&pool->state_lock);
        monitor_set_state(ctx->info.monitor_id, TS_THREAD_RUNNING, "Đang chạy tác vụ #%llu",
                          (unsigned long long)item.tag);

        int rc = item.fn(item.arg, item.tag, &ctx->info); 
        uint64_t exec = ts_now_ns() - start;
        monitor_add_ops(ctx->info.monitor_id, 1);

        ts_lock(&pool->state_lock);
        pool->exec_ns_total += exec;
        pool->stats[idx].busy_ns += exec;
        if (rc == 0) {
            pool->completed++;
            pool->stats[idx].tasks_done++;
        } else {
            pool->failed++;
            pool->stats[idx].tasks_failed++;
        }
        if (idle_locked(pool))
            ts_cond_broadcast(&pool->idle_cv); 
        ts_unlock(&pool->state_lock);
    }

    ts_lock(&pool->state_lock);
    pool->stats[idx].state = POOL_WORKER_STOPPED;
    ts_unlock(&pool->state_lock);
    monitor_set_state(ctx->info.monitor_id, TS_THREAD_FINISHED, "Luồng xử lý đã dừng");
    LOG_DEBUG(MOD, "Luồng xử lý đang thoát");
    return NULL;
}

int pool_create(ts_thread_pool_t **out, const ts_pool_config_t *cfg)
{
    if (out == NULL)
        return EINVAL;
    *out = NULL;
    if (cfg == NULL || cfg->workers < 1 || cfg->workers > TS_POOL_MAX_WORKERS ||
        cfg->queue_capacity < 1 || cfg->queue_capacity > TS_POOL_MAX_QUEUE)
        return EINVAL;
    ts_thread_pool_t *pool = calloc(1, sizeof *pool);
    if (pool == NULL)
        return ENOMEM;
    pool->threads = calloc((size_t)cfg->workers, sizeof *pool->threads);
    pool->ctx = calloc((size_t)cfg->workers, sizeof *pool->ctx);
    if (pool->threads == NULL || pool->ctx == NULL) {
        free(pool->threads);
        free(pool->ctx);
        free(pool);
        return ENOMEM;
    }
    int rc = tq_init(&pool->queue, cfg->queue_capacity);
    if (rc != 0)
        goto fail_alloc;
    if ((rc = pthread_mutex_init(&pool->state_lock, NULL)) != 0)
        goto fail_queue;
    if ((rc = ts_cond_init_clock(&pool->idle_cv, &pool->idle_clock)) != 0)
        goto fail_mutex;
    pool->accepting = true;
    pool->on_discard = cfg->on_discard;
    pool->discard_ctx = cfg->discard_ctx;
    pool->created_ns = ts_now_ns();
    atomic_init(&pool->discard_mode, false);
    const char *prefix = cfg->name_prefix != NULL ? cfg->name_prefix : "Luồng xử lý";

    for (int i = 0; i < cfg->workers; i++) {
        worker_ctx_t *ctx = &pool->ctx[i];
        ctx->pool = pool;
        ctx->info.index = i;
        snprintf(ctx->info.name, sizeof ctx->info.name, "%s-%02d", prefix, i + 1);
        ctx->info.monitor_id = monitor_register("Xử lý", "%s", ctx->info.name);
        pool->stats[i].state = POOL_WORKER_STARTING;
        rc = pthread_create(&pool->threads[i], NULL, worker_main, ctx);
        if (rc != 0) {
            
            LOG_ERROR(MOD, "pthread_create thất bại ở luồng %d (lỗi %d)", i + 1, rc);
            tq_close(&pool->queue);
            for (int k = 0; k < i; k++)
                TS_PT_CHECK(pthread_join(pool->threads[k], NULL));
            goto fail_cond;
        }
        pool->nthreads++;
    }
    LOG_INFO(MOD, "Đã tạo %d luồng xử lý, sức chứa hàng đợi %zu", cfg->workers,
             cfg->queue_capacity);
    *out = pool;
    return 0;

fail_cond:
    pthread_cond_destroy(&pool->idle_cv);
fail_mutex:
    pthread_mutex_destroy(&pool->state_lock);
fail_queue:
    tq_destroy(&pool->queue);
fail_alloc:
    free(pool->threads);
    free(pool->ctx);
    free(pool);
    return rc;
}

int pool_submit(ts_thread_pool_t *pool, ts_task_fn fn, void *arg, uint64_t tag, bool block)
{
    if (pool == NULL || fn == NULL)
        return EINVAL;
    ts_lock(&pool->state_lock);
    if (!pool->accepting) {
        pool->rejected++;
        ts_unlock(&pool->state_lock);
        return ECANCELED;
    }
    pool->submitted++; 
    ts_unlock(&pool->state_lock);

    ts_task_item_t item = { fn, arg, tag, 0 };
    tq_status_t st = tq_push(&pool->queue, &item, block); 
    if (st == TQ_OK)
        return 0;

    ts_lock(&pool->state_lock);
    pool->submitted--; 
    if (st == TQ_CLOSED)
        pool->rejected++;
    if (idle_locked(pool))
        ts_cond_broadcast(&pool->idle_cv);
    ts_unlock(&pool->state_lock);
    return st == TQ_FULL ? EAGAIN : ECANCELED;
}

int pool_wait_idle(ts_thread_pool_t *pool, long timeout_ms)
{
    int rc = 0;
    ts_lock(&pool->state_lock);
    if (timeout_ms < 0) {
        while (!idle_locked(pool))
            ts_cond_wait(&pool->idle_cv, &pool->state_lock);
    } else {
        struct timespec deadline;
        ts_deadline_after(pool->idle_clock, (uint64_t)timeout_ms * TS_NS_PER_MS, &deadline);
        while (!idle_locked(pool)) {
            int w = ts_cond_wait_until(&pool->idle_cv, &pool->state_lock, pool->idle_clock, &deadline);
            if (w == ETIMEDOUT) {
                rc = idle_locked(pool) ? 0 : ETIMEDOUT;
                break;
            }
        }
    }
    ts_unlock(&pool->state_lock);
    return rc;
}

int pool_shutdown(ts_thread_pool_t *pool, pool_shutdown_mode_t mode)
{
    if (pool == NULL || (mode != POOL_SHUTDOWN_GRACEFUL && mode != POOL_SHUTDOWN_IMMEDIATE))
        return EINVAL;
    ts_lock(&pool->state_lock);
    if (!pool->accepting) {
        while (!pool->stopped)
            ts_cond_wait(&pool->idle_cv, &pool->state_lock);
        ts_unlock(&pool->state_lock);
        return 0; 
    }
    if (mode == POOL_SHUTDOWN_IMMEDIATE)
        atomic_store(&pool->discard_mode, true);
    pool->accepting = false; 
    ts_unlock(&pool->state_lock);

    if (mode == POOL_SHUTDOWN_IMMEDIATE) {
        
        LOG_INFO(MOD, "Dừng ngay, sẽ hủy các tác vụ còn trong hàng");
    } else {
        LOG_INFO(MOD, "Dừng an toàn, đang hoàn tất %zu tác vụ còn trong hàng", tq_size(&pool->queue));
    }
    tq_close(&pool->queue); 
    for (int i = 0; i < pool->nthreads; i++)
        TS_PT_CHECK(pthread_join(pool->threads[i], NULL)); 

    ts_lock(&pool->state_lock);
    
    while (!idle_locked(pool))
        ts_cond_wait(&pool->idle_cv, &pool->state_lock);
    pool->stopped = true;
    ts_cond_broadcast(&pool->idle_cv);
    ts_unlock(&pool->state_lock);
    LOG_INFO(MOD, "Đã dừng nhóm luồng: %llu hoàn tất, %llu thất bại, %llu bị hủy",
             (unsigned long long)pool->completed, (unsigned long long)pool->failed,
             (unsigned long long)pool->discarded);
    return 0;
}

void pool_destroy(ts_thread_pool_t *pool)
{
    if (pool == NULL)
        return;
    pool_shutdown(pool, POOL_SHUTDOWN_GRACEFUL); 
    
    tq_destroy(&pool->queue);
    TS_PT_CHECK(pthread_cond_destroy(&pool->idle_cv));
    TS_PT_CHECK(pthread_mutex_destroy(&pool->state_lock));
    free(pool->threads);
    free(pool->ctx);
    free(pool);
}

void pool_snapshot(ts_thread_pool_t *pool, ts_pool_snapshot_t *out)
{
    tq_get_stats(&pool->queue, &out->queue); 
    ts_lock(&pool->state_lock);
    out->workers = pool->nthreads;
    out->accepting = pool->accepting;
    out->stopped = pool->stopped;
    out->submitted = pool->submitted;
    out->completed = pool->completed;
    out->failed = pool->failed;
    out->discarded = pool->discarded;
    out->rejected = pool->rejected;
    out->wait_ns_total = pool->wait_ns_total;
    out->wait_ns_max = pool->wait_ns_max;
    out->exec_ns_total = pool->exec_ns_total;
    out->uptime_ns = ts_now_ns() - pool->created_ns;
    out->busy = 0;
    for (int i = 0; i < pool->nthreads; i++) {
        out->worker[i] = pool->stats[i];
        if (pool->stats[i].state == POOL_WORKER_BUSY)
            out->busy++;
    }
    ts_unlock(&pool->state_lock);
}

int pool_worker_count(const ts_thread_pool_t *pool) { return pool->nthreads; }
