/*
 * task_manager.h - Module 11: Concurrent Task Processing System.
 *
 *   User input -> Task Dispatcher -> Bounded Task Queue -> Thread Pool
 *              -> Result Collector -> Statistics and Logging
 *
 * Synchronization actually used, each for a concrete reason:
 *   - pthread_rwlock_t  task registry / result store: many readers (UI,
 *                       list/show/stats queries), short writes on transitions;
 *   - mutex + condvar   intake queue between submitters and the dispatcher
 *                       thread (dispatcher sleeps until a task arrives);
 *   - thread pool       bounded queue (producer-consumer, back-pressure: the
 *                       dispatcher blocks when the pool queue is full);
 *   - mutex + condvar   aggregate statistics and "all tasks finished" waits;
 *   - POSIX semaphore   limits concurrent FILE tasks (I/O bound) to io_limit,
 *                       even if more workers are free;
 *   - lock ordering     REGISTRY(rwlock) -> STATS(mutex), checked at runtime.
 *
 * Task states: PENDING -> QUEUED -> RUNNING -> COMPLETED | FAILED,
 * and CANCELLED for PENDING/QUEUED tasks (safe, cooperative cancellation).
 */
#ifndef TS_TASK_MANAGER_H
#define TS_TASK_MANAGER_H

#include "common.h"
#include "thread_pool.h"

typedef enum {
    TASK_PRIME = 0,     /* count primes in [a, b]                    */
    TASK_SUM,           /* sum of a generated data set (count a, seed b) */
    TASK_TEXT,          /* analyze the text given in params.text     */
    TASK_FILE_STATS,    /* lines/words/bytes of the file params.text */
    TASK_CHECKSUM,      /* CRC-32 of the file params.text            */
    TASK_BLOCK,         /* generate+hash an independent block (a bytes, seed b) */
    TASK_TYPE_COUNT
} ts_task_type_t;

typedef enum {
    TASK_PENDING = 0,
    TASK_QUEUED,
    TASK_RUNNING,
    TASK_COMPLETED,
    TASK_FAILED,
    TASK_CANCELLED,
    TASK_STATUS_COUNT
} ts_task_status_t;

typedef struct {
    ts_task_type_t type;
    uint64_t       a;
    uint64_t       b;
    char           text[TS_TASK_TEXT_LEN];
} ts_task_params_t;

typedef struct {
    uint64_t         id;
    ts_task_type_t   type;
    ts_task_status_t status;
    int              worker_id;          /* 1-based, 0 = not assigned */
    uint64_t         submit_ns;
    uint64_t         queued_ns;
    uint64_t         start_ns;
    uint64_t         end_ns;
    uint64_t         wait_ns;            /* start - submit            */
    uint64_t         exec_ns;            /* end - start               */
    ts_task_params_t params;
    uint64_t         result_value;
    char             result_text[TS_TASK_RESULT_LEN];
    char             error[TS_TASK_ERROR_LEN];
} ts_task_record_t;

typedef struct {
    int    workers;
    int    queue_capacity;
    int    io_limit;
    size_t max_tasks;
} taskmgr_config_t;

typedef struct {
    uint64_t submitted;
    uint64_t completed;
    uint64_t failed;
    uint64_t cancelled;
    uint64_t exec_ns_total;
    uint64_t exec_ns_min;
    uint64_t exec_ns_max;
    uint64_t wait_ns_total;
} taskmgr_type_stats_t;

typedef struct {
    bool     accepting;
    int      workers;
    int      io_limit;
    int      io_active;
    int      io_max_observed;
    uint64_t submitted;
    uint64_t pending;
    uint64_t queued;
    uint64_t running;
    uint64_t completed;
    uint64_t failed;
    uint64_t cancelled;
    uint64_t uptime_ns;
    double   throughput;          /* finished tasks per second */
    double   avg_wait_ms;
    double   avg_exec_ms;
    size_t   max_tasks;
    long     lock_order_violations;
    taskmgr_type_stats_t per_type[TASK_TYPE_COUNT];
} taskmgr_stats_t;

typedef struct taskmgr taskmgr_t;

void taskmgr_default_config(taskmgr_config_t *cfg);
int  taskmgr_validate_config(const taskmgr_config_t *cfg, char *err, size_t errlen);
int  taskmgr_create(taskmgr_t **out, const taskmgr_config_t *cfg);

/* Validates parameters; returns 0, EINVAL, ENOSPC (registry full) or ECANCELED. */
int  taskmgr_submit(taskmgr_t *tm, const ts_task_params_t *params, uint64_t *id_out,
                    char *err, size_t errlen);
int  taskmgr_validate_params(const ts_task_params_t *params, char *err, size_t errlen);
/* Cancels a PENDING or QUEUED task: 0, ENOENT or EBUSY (already running/done). */
int  taskmgr_cancel(taskmgr_t *tm, uint64_t id);
int  taskmgr_get(taskmgr_t *tm, uint64_t id, ts_task_record_t *out);
/* Copies up to max records, newest first when newest_first is true. */
size_t taskmgr_list(taskmgr_t *tm, ts_task_record_t *out, size_t max, size_t skip,
                    bool newest_first, int status_filter);
void taskmgr_get_stats(taskmgr_t *tm, taskmgr_stats_t *out);
void taskmgr_pool_snapshot(taskmgr_t *tm, ts_pool_snapshot_t *out);
/* Waits until no task is PENDING/QUEUED/RUNNING. timeout_ms < 0: forever. */
int  taskmgr_wait_all(taskmgr_t *tm, long timeout_ms);
/* Owner serializes drain and destroy, and joins external callers before destroy.
 * Drain stops admission and finishes accepted tasks before joining workers. */
int  taskmgr_drain(taskmgr_t *tm);
void taskmgr_destroy(taskmgr_t *tm);

const char *taskmgr_type_name(ts_task_type_t type);
const char *taskmgr_status_name(ts_task_status_t status);
bool        taskmgr_parse_type(const char *text, ts_task_type_t *out);
bool        taskmgr_parse_status(const char *text, ts_task_status_t *out);

#endif /* TS_TASK_MANAGER_H */
