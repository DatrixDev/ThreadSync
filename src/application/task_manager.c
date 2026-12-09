/*
 * task_manager.c - Module 11: Concurrent Task Processing System.
 *
 * Data flow
 *   taskmgr_submit()   (any thread: CLI shell, TUI, script)
 *        |  record created in the registry as PENDING (write lock)
 *        v
 *   intake FIFO        (mutex + condvar) ---> Dispatcher thread
 *        |  dispatcher marks QUEUED and calls pool_submit(block = true):
 *        |  when the bounded queue is full the dispatcher sleeps
 *        |  (back-pressure, producer-consumer)
 *        v
 *   thread pool        workers execute taskmgr_execute()
 *        |  RUNNING -> COMPLETED / FAILED, result stored in the registry
 *        v
 *   result collector + statistics (stats mutex) + logger
 *
 * Lock hierarchy (Resource Ordering, checked by lock_order.c):
 *   registry rwlock (10)  ->  stats mutex (20)        intake mutex (30) alone
 * A thread that needs both registry and stats always takes the registry
 * first. Heavy work (computing, file I/O) is done with NO lock held.
 */
#include "task_manager.h"

#include "lock_order.h"
#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"
#include "workloads.h"

#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "TaskSys"

struct taskmgr {
    taskmgr_config_t  cfg;

    /* Registry / result store: many readers (list, show, UI), few writers. */
    pthread_rwlock_t  registry;
    ts_task_record_t *records;
    size_t            count;          /* records used; id = index + 1 */

    /* Aggregate statistics and the "Đã hoàn tất mọi tác vụ" condition. */
    pthread_mutex_t   stats_lock;
    pthread_cond_t    idle_cv;
    clockid_t         idle_clock;
    bool              accepting;
    uint64_t          submitted, pending, queued, running, completed, failed, cancelled;
    uint64_t          wait_ns_total, exec_ns_total, finished_count;
    taskmgr_type_stats_t per_type[TASK_TYPE_COUNT];

    /* Intake FIFO between submitters and the dispatcher thread. */
    pthread_mutex_t   intake_lock;
    pthread_cond_t    intake_cv;
    uint64_t         *intake;
    size_t            intake_head;
    size_t            intake_count;
    bool              intake_closed;
    pthread_t         dispatcher;
    bool              dispatcher_started;
    int               dispatcher_monitor_id;

    ts_thread_pool_t *pool;

    /* Semaphore limiting concurrent file (I/O bound) tasks. */
    sem_t             io_sem;
    atomic_int        io_active;
    atomic_int        io_max;

    uint64_t          created_ns;
    bool              drained;
};

static const char *const TYPE_NAMES[TASK_TYPE_COUNT] = { "prime", "sum", "text", "file",
                                                         "checksum", "block" };
static const char *const STATUS_NAMES[TASK_STATUS_COUNT] = { "PENDING", "QUEUED", "RUNNING",
                                                             "COMPLETED", "FAILED",
                                                             "CANCELLED" };

const char *taskmgr_type_name(ts_task_type_t type)
{
    static const char *const labels[TASK_TYPE_COUNT] = { "Nguyên tố", "Tổng", "Văn bản", "Tệp", "Mã kiểm", "Khối" };
    return ((int)type >= 0 && type < TASK_TYPE_COUNT) ? labels[type] : "?";
}

const char *taskmgr_status_name(ts_task_status_t status)
{
    static const char *const labels[TASK_STATUS_COUNT] = {
        "Chờ gửi", "Trong hàng", "Đang chạy", "Hoàn tất", "Thất bại", "Đã hủy"
    };
    return ((int)status >= 0 && status < TASK_STATUS_COUNT) ? labels[status] : "?";
}

bool taskmgr_parse_type(const char *text, ts_task_type_t *out)
{
    for (int i = 0; i < TASK_TYPE_COUNT; i++) {
        if (ts_str_ieq(text, TYPE_NAMES[i])) {
            *out = (ts_task_type_t)i;
            return true;
        }
    }
    return false;
}

bool taskmgr_parse_status(const char *text, ts_task_status_t *out)
{
    for (int i = 0; i < TASK_STATUS_COUNT; i++) {
        if (ts_str_ieq(text, STATUS_NAMES[i])) {
            *out = (ts_task_status_t)i;
            return true;
        }
    }
    return false;
}

/* ---------------- lock helpers with rank checking ---------------- */

static void reg_rdlock(taskmgr_t *tm)
{
    lock_order_acquire(TS_RANK_TASK_REGISTRY, "Danh sách tác vụ (đọc)");
    TS_PT_CHECK(pthread_rwlock_rdlock(&tm->registry));
}

static void reg_wrlock(taskmgr_t *tm)
{
    lock_order_acquire(TS_RANK_TASK_REGISTRY, "Danh sách tác vụ (ghi)");
    TS_PT_CHECK(pthread_rwlock_wrlock(&tm->registry));
}

static void reg_unlock(taskmgr_t *tm)
{
    TS_PT_CHECK(pthread_rwlock_unlock(&tm->registry));
    lock_order_release(TS_RANK_TASK_REGISTRY);
}

static void stats_lock(taskmgr_t *tm)
{
    lock_order_acquire(TS_RANK_TASK_STATS, "Thống kê tác vụ");
    ts_lock(&tm->stats_lock);
}

static void stats_unlock(taskmgr_t *tm)
{
    ts_unlock(&tm->stats_lock);
    lock_order_release(TS_RANK_TASK_STATS);
}

static void intake_lock(taskmgr_t *tm)
{
    lock_order_acquire(TS_RANK_TASK_INTAKE, "Tiếp nhận tác vụ");
    ts_lock(&tm->intake_lock);
}

static void intake_unlock(taskmgr_t *tm)
{
    ts_unlock(&tm->intake_lock);
    lock_order_release(TS_RANK_TASK_INTAKE);
}

/* stats_lock must be held */
static bool idle_locked(const taskmgr_t *tm)
{
    return tm->pending + tm->queued + tm->running == 0;
}

static void notify_if_idle_locked(taskmgr_t *tm)
{
    if (idle_locked(tm))
        ts_cond_broadcast(&tm->idle_cv);
}

/* ---------------- configuration ---------------- */

void taskmgr_default_config(taskmgr_config_t *cfg)
{
    int cpus = ts_cpu_count();
    cfg->workers = cpus < 2 ? 2 : (cpus > 8 ? 8 : cpus);
    cfg->queue_capacity = 16;
    cfg->io_limit = 2;
    cfg->max_tasks = TS_TASK_DEFAULT_MAX;
}

int taskmgr_validate_config(const taskmgr_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->workers < 1 || cfg->workers > TS_POOL_MAX_WORKERS) {
        snprintf(err, errlen, "Số luồng xử lý phải từ 1 đến %d", TS_POOL_MAX_WORKERS);
        return EINVAL;
    }
    if (cfg->queue_capacity < 1 || cfg->queue_capacity > 4096) {
        snprintf(err, errlen, "Sức chứa hàng đợi phải từ 1 đến 4096");
        return EINVAL;
    }
    if (cfg->io_limit < 1 || cfg->io_limit > 64) {
        snprintf(err, errlen, "Giới hạn I/O phải từ 1 đến 64");
        return EINVAL;
    }
    if (cfg->max_tasks < 1 || cfg->max_tasks > TS_TASK_ABS_MAX) {
        snprintf(err, errlen, "Số tác vụ tối đa phải từ 1 đến %d", TS_TASK_ABS_MAX);
        return EINVAL;
    }
    return 0;
}

int taskmgr_validate_params(const ts_task_params_t *p, char *err, size_t errlen)
{
    switch (p->type) {
    case TASK_PRIME:
        if (p->a > p->b || p->b - p->a >= TS_TASK_MAX_RANGE || p->b > 10000000000ULL) {
            snprintf(err, errlen, "Miền số nguyên tố cần lo <= hi <= 1e10 và hi-lo < %llu",
                     (unsigned long long)TS_TASK_MAX_RANGE);
            return EINVAL;
        }
        return 0;
    case TASK_SUM:
        if (p->a < 1 || p->a > TS_TASK_MAX_RANGE) {
            snprintf(err, errlen, "Số phần tử cần tính tổng phải từ 1 đến %llu",
                     (unsigned long long)TS_TASK_MAX_RANGE);
            return EINVAL;
        }
        return 0;
    case TASK_TEXT:
    case TASK_FILE_STATS:
    case TASK_CHECKSUM:
        if (p->text[0] == '\0') {
            snprintf(err, errlen, "Tác vụ %s cần %s khác rỗng", taskmgr_type_name(p->type),
                     p->type == TASK_TEXT ? "text" : "đường dẫn tệp");
            return EINVAL;
        }
        return 0;
    case TASK_BLOCK:
        if (p->a < 1 || p->a > TS_TASK_MAX_BLOCK) {
            snprintf(err, errlen, "Kích thước khối phải từ 1 đến %llu byte",
                     (unsigned long long)TS_TASK_MAX_BLOCK);
            return EINVAL;
        }
        return 0;
    default:
        snprintf(err, errlen, "Loại tác vụ không hợp lệ");
        return EINVAL;
    }
}

/* ---------------- task execution (worker threads) ---------------- */

static bool is_io_task(ts_task_type_t type)
{
    return type == TASK_FILE_STATS || type == TASK_CHECKSUM;
}

static int run_kernel(const ts_task_params_t *p, uint64_t *value, char *text, size_t tlen,
                      char *err, size_t elen)
{
    ts_text_stats_t st;
    char top[48];
    switch (p->type) {
    case TASK_PRIME:
        *value = ts_count_primes(p->a, p->b);
        snprintf(text, tlen, "%llu số nguyên tố trong [%llu, %llu]", (unsigned long long)*value,
                 (unsigned long long)p->a, (unsigned long long)p->b);
        return 0;
    case TASK_SUM:
        *value = ts_generated_sum(p->a, p->b);
        snprintf(text, tlen, "Tổng %llu giá trị (hạt giống %llu) = %llu", (unsigned long long)p->a,
                 (unsigned long long)p->b, (unsigned long long)*value);
        return 0;
    case TASK_TEXT:
        ts_text_stats_init(&st);
        ts_text_stats_feed(&st, p->text, strlen(p->text));
        ts_text_stats_finish(&st);
        ts_text_top_letters(&st, top, sizeof top);
        *value = st.words;
        snprintf(text, tlen, "%llu từ, %llu ký tự, %llu chữ cái, từ dài nhất %llu, phổ biến nhất %s",
                 (unsigned long long)st.words, (unsigned long long)st.bytes,
                 (unsigned long long)st.letters, (unsigned long long)st.longest_word, top);
        return 0;
    case TASK_FILE_STATS: {
        int rc = ts_file_analyze(p->text, &st, NULL, err, elen);
        if (rc != 0)
            return rc;
        *value = st.bytes;
        snprintf(text, tlen, "%llu dòng, %llu từ, %llu byte", (unsigned long long)st.lines,
                 (unsigned long long)st.words, (unsigned long long)st.bytes);
        return 0;
    }
    case TASK_CHECKSUM: {
        uint32_t crc = 0;
        int rc = ts_file_analyze(p->text, &st, &crc, err, elen);
        if (rc != 0)
            return rc;
        *value = crc;
        snprintf(text, tlen, "CRC-32 %08x trên %llu byte", (unsigned)crc,
                 (unsigned long long)st.bytes);
        return 0;
    }
    case TASK_BLOCK: {
        uint8_t *buf = malloc((size_t)p->a);
        if (buf == NULL) {
            snprintf(err, elen, "Không cấp phát được %llu byte", (unsigned long long)p->a);
            return ENOMEM;
        }
        ts_block_generate(buf, (size_t)p->a, p->b);
        uint64_t hash = ts_fnv1a64(buf, (size_t)p->a, TS_FNV1A64_INIT);
        unsigned mn = 255, mx = 0;
        uint64_t total = 0;
        for (uint64_t i = 0; i < p->a; i++) {
            if (buf[i] < mn) mn = buf[i];
            if (buf[i] > mx) mx = buf[i];
            total += buf[i];
        }
        free(buf);
        *value = hash;
        snprintf(text, tlen, "FNV-1a %016llx, nhỏ nhất %u, lớn nhất %u, trung bình %.2f",
                 (unsigned long long)hash, mn, mx, (double)total / (double)p->a);
        return 0;
    }
    default:
        snprintf(err, elen, "Loại tác vụ không hợp lệ");
        return EINVAL;
    }
}

static void io_acquire(taskmgr_t *tm, const ts_worker_info_t *w, uint64_t id)
{
    if (sem_trywait(&tm->io_sem) != 0) {
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "Tác vụ #%llu đang chờ suất I/O",
                          (unsigned long long)id);
        LOG_DEBUG(MOD, "Tác vụ #%llu chờ suất I/O", (unsigned long long)id);
        ts_sem_wait(&tm->io_sem);
    }
    int now = atomic_fetch_add(&tm->io_active, 1) + 1;
    ts_atomic_max_int(&tm->io_max, now);
}

static void io_release(taskmgr_t *tm)
{
    atomic_fetch_sub(&tm->io_active, 1);
    ts_sem_post(&tm->io_sem);
}

static int taskmgr_execute(void *arg, uint64_t id, const ts_worker_info_t *w)
{
    taskmgr_t *tm = arg;
    ts_task_params_t params;
    uint64_t start = ts_now_ns();

    reg_wrlock(tm);
    ts_task_record_t *rec = &tm->records[id - 1];
    if (rec->status != TASK_QUEUED) { /* cancelled while waiting in the queue */
        reg_unlock(tm);
        return 0;
    }
    rec->status = TASK_RUNNING;
    rec->worker_id = w->index + 1;
    rec->start_ns = start;
    rec->wait_ns = start - rec->submit_ns;
    params = rec->params; /* private copy: work below runs without the lock */
    stats_lock(tm);       /* registry(10) -> stats(20): correct order */
    tm->queued--;
    tm->running++;
    stats_unlock(tm);
    reg_unlock(tm);

    monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "Tác vụ #%llu (%s)",
                      (unsigned long long)id, taskmgr_type_name(params.type));
    LOG_INFO(MOD, "Tác vụ #%llu bắt đầu (%s)", (unsigned long long)id,
             taskmgr_type_name(params.type));

    char text[TS_TASK_RESULT_LEN] = "";
    char err[TS_TASK_ERROR_LEN] = "";
    uint64_t value = 0;
    bool io = is_io_task(params.type);
    if (io)
        io_acquire(tm, w, id);
    if (io)
        monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "Tác vụ #%llu (%s, đã nhận suất I/O)",
                          (unsigned long long)id, taskmgr_type_name(params.type));
    int rc = run_kernel(&params, &value, text, sizeof text, err, sizeof err);
    if (io)
        io_release(tm);
    uint64_t end = ts_now_ns();

    reg_wrlock(tm);
    rec = &tm->records[id - 1];
    rec->end_ns = end;
    rec->exec_ns = end - rec->start_ns;
    rec->result_value = value;
    ts_strlcpy(rec->result_text, text, sizeof rec->result_text);
    ts_strlcpy(rec->error, err, sizeof rec->error);
    rec->status = rc == 0 ? TASK_COMPLETED : TASK_FAILED;
    uint64_t exec = rec->exec_ns;
    uint64_t wait = rec->wait_ns;
    stats_lock(tm);
    tm->running--;
    taskmgr_type_stats_t *ts = &tm->per_type[params.type];
    if (rc == 0) {
        tm->completed++;
        ts->completed++;
    } else {
        tm->failed++;
        ts->failed++;
    }
    tm->finished_count++;
    tm->wait_ns_total += wait;
    tm->exec_ns_total += exec;
    ts->exec_ns_total += exec;
    ts->wait_ns_total += wait;
    if (exec < ts->exec_ns_min)
        ts->exec_ns_min = exec;
    if (exec > ts->exec_ns_max)
        ts->exec_ns_max = exec;
    notify_if_idle_locked(tm);
    stats_unlock(tm);
    reg_unlock(tm);

    if (rc == 0)
        LOG_INFO(MOD, "Tác vụ #%llu hoàn tất sau %.3f ms: %s", (unsigned long long)id,
                 ts_ns_to_ms(exec), text);
    else
        LOG_WARN(MOD, "Tác vụ #%llu thất bại: %s", (unsigned long long)id, err);
    return rc == 0 ? 0 : 1;
}

/* ---------------- dispatcher thread ---------------- */

static void mark_cancelled_locked(taskmgr_t *tm, ts_task_record_t *rec, const char *why)
{
    /* registry write lock held by the caller */
    stats_lock(tm);
    if (rec->status == TASK_PENDING)
        tm->pending--;
    else if (rec->status == TASK_QUEUED)
        tm->queued--;
    tm->cancelled++;
    tm->per_type[rec->type].cancelled++;
    notify_if_idle_locked(tm);
    stats_unlock(tm);
    rec->status = TASK_CANCELLED;
    rec->end_ns = ts_now_ns();
    ts_strlcpy(rec->error, why, sizeof rec->error);
}

static void *dispatcher_main(void *p)
{
    taskmgr_t *tm = p;
    logger_set_thread_name("Bộ điều phối");
    LOG_DEBUG(MOD, "Bộ điều phối đã khởi động");
    for (;;) {
        intake_lock(tm);
        while (tm->intake_count == 0 && !tm->intake_closed) {
            monitor_set_state(tm->dispatcher_monitor_id, TS_THREAD_WAITING, "Đang chờ dữ liệu vào");
            ts_cond_wait(&tm->intake_cv, &tm->intake_lock);
        }
        if (tm->intake_count == 0) { /* closed and empty */
            intake_unlock(tm);
            break;
        }
        uint64_t id = tm->intake[tm->intake_head];
        tm->intake_head = (tm->intake_head + 1) % tm->cfg.max_tasks;
        tm->intake_count--;
        intake_unlock(tm);

        reg_wrlock(tm);
        ts_task_record_t *rec = &tm->records[id - 1];
        if (rec->status != TASK_PENDING) { /* cancelled before dispatch */
            reg_unlock(tm);
            continue;
        }
        rec->status = TASK_QUEUED;
        rec->queued_ns = ts_now_ns();
        stats_lock(tm);
        tm->pending--;
        tm->queued++;
        stats_unlock(tm);
        reg_unlock(tm);

        monitor_set_state(tm->dispatcher_monitor_id, TS_THREAD_RUNNING, "Đang điều phối #%llu",
                          (unsigned long long)id);
        /* Blocks while the bounded queue is full: the dispatcher is the
         * producer of the pool queue. */
        int rc = pool_submit(tm->pool, taskmgr_execute, tm, id, true);
        if (rc != 0) {
            reg_wrlock(tm);
            rec = &tm->records[id - 1];
            if (rec->status == TASK_QUEUED)
                mark_cancelled_locked(tm, rec, "Nhóm luồng từ chối tác vụ");
            reg_unlock(tm);
            LOG_WARN(MOD, "Nhóm luồng từ chối tác vụ #%llu (lỗi %d)", (unsigned long long)id, rc);
        } else {
            LOG_DEBUG(MOD, "Tác vụ #%llu đã vào hàng đợi", (unsigned long long)id);
        }
    }
    monitor_set_state(tm->dispatcher_monitor_id, TS_THREAD_FINISHED, "Bộ điều phối đã dừng");
    return NULL;
}

/* ---------------- lifecycle ---------------- */

int taskmgr_create(taskmgr_t **out, const taskmgr_config_t *cfg)
{
    char err[128];
    *out = NULL;
    if (taskmgr_validate_config(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    taskmgr_t *tm = calloc(1, sizeof *tm);
    if (tm == NULL)
        return ENOMEM;
    tm->cfg = *cfg;
    tm->records = calloc(cfg->max_tasks, sizeof *tm->records);
    tm->intake = calloc(cfg->max_tasks, sizeof *tm->intake);
    if (tm->records == NULL || tm->intake == NULL) {
        free(tm->records);
        free(tm->intake);
        free(tm);
        return ENOMEM;
    }
    int rc;
    if ((rc = pthread_rwlock_init(&tm->registry, NULL)) != 0)
        goto fail_mem;
    if ((rc = pthread_mutex_init(&tm->stats_lock, NULL)) != 0)
        goto fail_rw;
    if ((rc = ts_cond_init_clock(&tm->idle_cv, &tm->idle_clock)) != 0)
        goto fail_stats;
    if ((rc = pthread_mutex_init(&tm->intake_lock, NULL)) != 0)
        goto fail_idle;
    if ((rc = pthread_cond_init(&tm->intake_cv, NULL)) != 0)
        goto fail_intake;
    if (sem_init(&tm->io_sem, 0, (unsigned)cfg->io_limit) != 0) {
        rc = errno;
        goto fail_intake_cv;
    }
    atomic_init(&tm->io_active, 0);
    atomic_init(&tm->io_max, 0);
    for (int t = 0; t < TASK_TYPE_COUNT; t++)
        tm->per_type[t].exec_ns_min = UINT64_MAX;
    tm->accepting = true;
    tm->created_ns = ts_now_ns();

    ts_pool_config_t pcfg = { cfg->workers, (size_t)cfg->queue_capacity, "Luồng xử lý", NULL, NULL };
    if ((rc = pool_create(&tm->pool, &pcfg)) != 0)
        goto fail_sem;
    tm->dispatcher_monitor_id = monitor_register("Điều phối", "Bộ điều phối");
    if ((rc = pthread_create(&tm->dispatcher, NULL, dispatcher_main, tm)) != 0) {
        pool_destroy(tm->pool);
        goto fail_sem;
    }
    tm->dispatcher_started = true;
    LOG_INFO(MOD, "Hệ thống tác vụ đã chạy: %d luồng, hàng đợi %d, giới hạn I/O %d",
             cfg->workers, cfg->queue_capacity, cfg->io_limit);
    *out = tm;
    return 0;

fail_sem:
    sem_destroy(&tm->io_sem);
fail_intake_cv:
    pthread_cond_destroy(&tm->intake_cv);
fail_intake:
    pthread_mutex_destroy(&tm->intake_lock);
fail_idle:
    pthread_cond_destroy(&tm->idle_cv);
fail_stats:
    pthread_mutex_destroy(&tm->stats_lock);
fail_rw:
    pthread_rwlock_destroy(&tm->registry);
fail_mem:
    free(tm->records);
    free(tm->intake);
    free(tm);
    return rc;
}

int taskmgr_submit(taskmgr_t *tm, const ts_task_params_t *params, uint64_t *id_out, char *err,
                   size_t errlen)
{
    if (taskmgr_validate_params(params, err, errlen) != 0)
        return EINVAL;
    uint64_t now = ts_now_ns();
    reg_wrlock(tm);
    stats_lock(tm);
    if (!tm->accepting) {
        stats_unlock(tm);
        reg_unlock(tm);
        snprintf(err, errlen, "Đang xử lý nốt các tác vụ đã nhận, đã ngừng nhận tác vụ mới");
        return ECANCELED;
    }
    if (tm->count >= tm->cfg.max_tasks) {
        stats_unlock(tm);
        reg_unlock(tm);
        snprintf(err, errlen, "Danh sách đã đầy (%zu tác vụ)", tm->cfg.max_tasks);
        return ENOSPC;
    }
    ts_task_record_t *rec = &tm->records[tm->count];
    memset(rec, 0, sizeof *rec);
    rec->id = ++tm->count;
    rec->type = params->type;
    rec->status = TASK_PENDING;
    rec->submit_ns = now;
    rec->params = *params;
    rec->params.text[sizeof rec->params.text - 1] = '\0';
    uint64_t id = rec->id;
    tm->submitted++;
    tm->pending++;
    tm->per_type[params->type].submitted++;
    stats_unlock(tm);
    reg_unlock(tm);

    /* Hand the id to the dispatcher (never full: capacity == max_tasks). */
    intake_lock(tm);
    size_t tail = (tm->intake_head + tm->intake_count) % tm->cfg.max_tasks;
    tm->intake[tail] = id;
    tm->intake_count++;
    ts_cond_signal(&tm->intake_cv);
    intake_unlock(tm);

    LOG_INFO(MOD, "Đã gửi tác vụ #%llu (%s)", (unsigned long long)id,
             taskmgr_type_name(params->type));
    if (id_out != NULL)
        *id_out = id;
    return 0;
}

int taskmgr_cancel(taskmgr_t *tm, uint64_t id)
{
    reg_wrlock(tm);
    if (id == 0 || id > tm->count) {
        reg_unlock(tm);
        return ENOENT;
    }
    ts_task_record_t *rec = &tm->records[id - 1];
    if (rec->status != TASK_PENDING && rec->status != TASK_QUEUED) {
        reg_unlock(tm);
        return EBUSY;
    }
    mark_cancelled_locked(tm, rec, "Người dùng đã hủy");
    reg_unlock(tm);
    LOG_INFO(MOD, "Đã hủy tác vụ #%llu", (unsigned long long)id);
    return 0;
}

static size_t cancel_all_unstarted(taskmgr_t *tm)
{
    size_t n = 0;
    reg_wrlock(tm);
    for (size_t i = 0; i < tm->count; i++) {
        ts_task_record_t *rec = &tm->records[i];
        if (rec->status == TASK_PENDING || rec->status == TASK_QUEUED) {
            mark_cancelled_locked(tm, rec, "Đã hủy khi dừng hệ thống");
            n++;
        }
    }
    reg_unlock(tm);
    if (n > 0)
        LOG_INFO(MOD, "Đã hủy %zu tác vụ chưa chạy", n);
    return n;
}

int taskmgr_get(taskmgr_t *tm, uint64_t id, ts_task_record_t *out)
{
    int rc = 0;
    reg_rdlock(tm); /* shared lock: readers do not block each other */
    if (id == 0 || id > tm->count)
        rc = ENOENT;
    else
        *out = tm->records[id - 1];
    reg_unlock(tm);
    return rc;
}

size_t taskmgr_list(taskmgr_t *tm, ts_task_record_t *out, size_t max, size_t skip,
                    bool newest_first, int status_filter)
{
    size_t copied = 0;
    reg_rdlock(tm);
    for (size_t k = 0; k < tm->count && copied < max; k++) {
        size_t i = newest_first ? tm->count - 1 - k : k;
        const ts_task_record_t *rec = &tm->records[i];
        if (status_filter >= 0 && (int)rec->status != status_filter)
            continue;
        if (skip > 0) {
            skip--;
            continue;
        }
        out[copied++] = *rec;
    }
    reg_unlock(tm);
    return copied;
}

void taskmgr_get_stats(taskmgr_t *tm, taskmgr_stats_t *out)
{
    memset(out, 0, sizeof *out);
    stats_lock(tm);
    out->accepting = tm->accepting;
    out->submitted = tm->submitted;
    out->pending = tm->pending;
    out->queued = tm->queued;
    out->running = tm->running;
    out->completed = tm->completed;
    out->failed = tm->failed;
    out->cancelled = tm->cancelled;
    memcpy(out->per_type, tm->per_type, sizeof out->per_type);
    uint64_t finished = tm->finished_count;
    out->avg_wait_ms = finished ? ts_ns_to_ms(tm->wait_ns_total) / (double)finished : 0;
    out->avg_exec_ms = finished ? ts_ns_to_ms(tm->exec_ns_total) / (double)finished : 0;
    stats_unlock(tm);
    for (int t = 0; t < TASK_TYPE_COUNT; t++)
        if (out->per_type[t].exec_ns_min == UINT64_MAX)
            out->per_type[t].exec_ns_min = 0;
    out->workers = tm->cfg.workers;
    out->io_limit = tm->cfg.io_limit;
    out->io_active = atomic_load(&tm->io_active);
    out->io_max_observed = atomic_load(&tm->io_max);
    out->max_tasks = tm->cfg.max_tasks;
    out->uptime_ns = ts_now_ns() - tm->created_ns;
    out->throughput = out->uptime_ns > 0
                          ? (double)(out->completed + out->failed) * 1e9 / (double)out->uptime_ns
                          : 0;
    out->lock_order_violations = lock_order_violations();
}

void taskmgr_pool_snapshot(taskmgr_t *tm, ts_pool_snapshot_t *out)
{
    pool_snapshot(tm->pool, out);
}

int taskmgr_wait_all(taskmgr_t *tm, long timeout_ms)
{
    int rc = 0;
    uint64_t deadline = timeout_ms >= 0 ? ts_now_ns() + (uint64_t)timeout_ms * TS_NS_PER_MS : 0;
    stats_lock(tm);
    while (!idle_locked(tm)) {
        if (timeout_ms < 0) {
            if (runtime_interrupted()) { /* Ctrl+C while waiting */
                rc = EINTR;
                break;
            }
            ts_cond_timedwait_ns(&tm->idle_cv, &tm->stats_lock, tm->idle_clock,
                                 200 * TS_NS_PER_MS);
        } else {
            uint64_t now = ts_now_ns();
            if (now >= deadline) {
                rc = ETIMEDOUT;
                break;
            }
            ts_cond_timedwait_ns(&tm->idle_cv, &tm->stats_lock, tm->idle_clock, deadline - now);
        }
    }
    stats_unlock(tm);
    return rc;
}

int taskmgr_drain(taskmgr_t *tm)
{
    if (tm->drained)
        return 0;
    stats_lock(tm);
    tm->accepting = false; /* 1. no new task from now on */
    stats_unlock(tm);
    LOG_INFO(MOD, "Đã ngừng nhận tác vụ mới, đang hoàn tất tác vụ đã nhận");

    if (taskmgr_wait_all(tm, -1) == EINTR) { /* 2. finish accepted tasks */
        cancel_all_unstarted(tm);            /*    interrupted: skip unstarted */
        stats_lock(tm);
        while (!idle_locked(tm))
            ts_cond_timedwait_ns(&tm->idle_cv, &tm->stats_lock, tm->idle_clock,
                                 200 * TS_NS_PER_MS);
        stats_unlock(tm);
    }

    intake_lock(tm); /* 3. stop the dispatcher */
    tm->intake_closed = true;
    ts_cond_broadcast(&tm->intake_cv);
    intake_unlock(tm);
    if (tm->dispatcher_started)
        TS_PT_CHECK(pthread_join(tm->dispatcher, NULL));
    tm->dispatcher_started = false;

    pool_shutdown(tm->pool, POOL_SHUTDOWN_GRACEFUL); /* 4. stop and join workers */
    tm->drained = true;
    LOG_INFO(MOD, "Hoàn tất: %llu thành công, %llu thất bại, %llu đã hủy",
             (unsigned long long)tm->completed, (unsigned long long)tm->failed,
             (unsigned long long)tm->cancelled);
    return 0;
}

void taskmgr_destroy(taskmgr_t *tm)
{
    if (tm == NULL)
        return;
    taskmgr_drain(tm); /* joins the dispatcher and every worker first */
    pool_destroy(tm->pool);
    sem_destroy(&tm->io_sem);
    TS_PT_CHECK(pthread_cond_destroy(&tm->intake_cv));
    TS_PT_CHECK(pthread_mutex_destroy(&tm->intake_lock));
    TS_PT_CHECK(pthread_cond_destroy(&tm->idle_cv));
    TS_PT_CHECK(pthread_mutex_destroy(&tm->stats_lock));
    TS_PT_CHECK(pthread_rwlock_destroy(&tm->registry));
    free(tm->records);
    free(tm->intake);
    free(tm);
}
