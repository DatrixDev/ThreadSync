
#ifndef TS_TASK_MANAGER_H
#define TS_TASK_MANAGER_H

#include "common.h"
#include "thread_pool.h"

typedef enum {
    TASK_PRIME = 0,     
    TASK_SUM,           
    TASK_TEXT,          
    TASK_FILE_STATS,    
    TASK_CHECKSUM,      
    TASK_BLOCK,         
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
    int              worker_id;          
    uint64_t         submit_ns;
    uint64_t         queued_ns;
    uint64_t         start_ns;
    uint64_t         end_ns;
    uint64_t         wait_ns;            
    uint64_t         exec_ns;            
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
    double   throughput;          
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


int  taskmgr_submit(taskmgr_t *tm, const ts_task_params_t *params, uint64_t *id_out,
                    char *err, size_t errlen);
int  taskmgr_validate_params(const ts_task_params_t *params, char *err, size_t errlen);

int  taskmgr_cancel(taskmgr_t *tm, uint64_t id);
int  taskmgr_get(taskmgr_t *tm, uint64_t id, ts_task_record_t *out);

size_t taskmgr_list(taskmgr_t *tm, ts_task_record_t *out, size_t max, size_t skip,
                    bool newest_first, int status_filter);
void taskmgr_get_stats(taskmgr_t *tm, taskmgr_stats_t *out);
void taskmgr_pool_snapshot(taskmgr_t *tm, ts_pool_snapshot_t *out);

int  taskmgr_wait_all(taskmgr_t *tm, long timeout_ms);

int  taskmgr_drain(taskmgr_t *tm);
void taskmgr_destroy(taskmgr_t *tm);

const char *taskmgr_type_name(ts_task_type_t type);
const char *taskmgr_status_name(ts_task_status_t status);
bool        taskmgr_parse_type(const char *text, ts_task_type_t *out);
bool        taskmgr_parse_status(const char *text, ts_task_status_t *out);

#endif 
