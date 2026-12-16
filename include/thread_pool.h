
#ifndef TS_THREAD_POOL_H
#define TS_THREAD_POOL_H

#include "common.h"
#include "task_queue.h"

typedef enum {
    POOL_WORKER_STARTING = 0,
    POOL_WORKER_IDLE,
    POOL_WORKER_BUSY,
    POOL_WORKER_STOPPED
} pool_worker_state_t;

typedef struct ts_worker_info {
    int  index;                 
    int  monitor_id;            
    char name[TS_NAME_LEN];     
} ts_worker_info_t;

typedef void (*ts_discard_fn)(void *arg, uint64_t tag, void *ctx);

typedef struct {
    int           workers;
    size_t        queue_capacity;
    const char   *name_prefix;   
    ts_discard_fn on_discard;    
    void         *discard_ctx;
} ts_pool_config_t;

typedef enum {
    POOL_SHUTDOWN_GRACEFUL = 0,
    POOL_SHUTDOWN_IMMEDIATE
} pool_shutdown_mode_t;

typedef struct {
    pool_worker_state_t state;
    uint64_t            current_tag;
    uint64_t            tasks_done;
    uint64_t            tasks_failed;
    uint64_t            busy_ns;
} ts_pool_worker_stats_t;

typedef struct {
    int        workers;
    int        busy;
    bool       accepting;
    bool       stopped;
    uint64_t   submitted;
    uint64_t   completed;
    uint64_t   failed;
    uint64_t   discarded;
    uint64_t   rejected;
    uint64_t   wait_ns_total;
    uint64_t   wait_ns_max;
    uint64_t   exec_ns_total;
    uint64_t   uptime_ns;
    tq_stats_t queue;
    ts_pool_worker_stats_t worker[TS_POOL_MAX_WORKERS];
} ts_pool_snapshot_t;

typedef struct ts_thread_pool ts_thread_pool_t;

int  pool_create(ts_thread_pool_t **out, const ts_pool_config_t *cfg);

int  pool_submit(ts_thread_pool_t *pool, ts_task_fn fn, void *arg, uint64_t tag, bool block);

int  pool_wait_idle(ts_thread_pool_t *pool, long timeout_ms);
int  pool_shutdown(ts_thread_pool_t *pool, pool_shutdown_mode_t mode);
void pool_destroy(ts_thread_pool_t *pool);
void pool_snapshot(ts_thread_pool_t *pool, ts_pool_snapshot_t *out);
int  pool_worker_count(const ts_thread_pool_t *pool);
const char *pool_worker_state_name(pool_worker_state_t state);

#endif 
