/*
 * reader_writer.c - Module 8: Reader-Writer problem.
 *
 * pthread_rwlock_t rules:
 *   - pthread_rwlock_rdlock(): shared access, any number of readers at once,
 *     blocks while a writer holds the lock;
 *   - pthread_rwlock_wrlock(): exclusive access, blocks while any reader or
 *     writer holds the lock.
 * Readers first try the non-blocking variant (tryrdlock / trywrlock) so that
 * contention can be counted, then block with the normal call.
 *
 * Invariant of the shared database: records[i] == version for every i. A
 * writer updates the records one by one and pauses in the middle, so a reader
 * running at the same time as a writer would see a mix of old and new values
 * (inconsistent read). Atomic occupancy counters double-check the exclusion
 * rules; both checks must report zero violations.
 */
#include "reader_writer.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "RWLock"
#define RW_RECORDS 16

static const char *const LOCK_NAMES[] = { "compare", "rwlock", "mutex" };

const char *rw_lock_name(rw_lock_kind_t kind)
{
    if ((int)kind < 0 || kind > RW_LOCK_MUTEX)
        return "?";
    return LOCK_NAMES[kind];
}

void rw_default_config(rw_config_t *cfg)
{
    cfg->readers = 6;
    cfg->writers = 2;
    cfg->ops = 25;
    cfg->read_us = 20000;
    cfg->write_us = 30000;
    cfg->think_us = 10000;
    cfg->lock = RW_LOCK_COMPARE;
}

int rw_validate(const rw_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->readers < 0 || cfg->readers > 32 || cfg->writers < 0 || cfg->writers > 16 ||
        cfg->readers + cfg->writers < 1) {
        snprintf(err, errlen, "readers in [0,32], writers in [0,16], at least one thread");
        return EINVAL;
    }
    if (cfg->ops < 1 || cfg->ops > 100000) {
        snprintf(err, errlen, "operations must be in [1, 100000]");
        return EINVAL;
    }
    if (cfg->read_us < 0 || cfg->read_us > 1000000 || cfg->write_us < 0 ||
        cfg->write_us > 1000000 || cfg->think_us < 0 || cfg->think_us > 1000000) {
        snprintf(err, errlen, "durations must be in [0, 1000000] us");
        return EINVAL;
    }
    if ((int)cfg->lock < 0 || cfg->lock > RW_LOCK_MUTEX) {
        snprintf(err, errlen, "unknown lock kind");
        return EINVAL;
    }
    return 0;
}

typedef struct {
    rw_lock_kind_t   kind;
    pthread_rwlock_t rw;
    pthread_mutex_t  mtx;
    /* shared database: protected by rw (or mtx in mutex mode) */
    uint64_t         version;
    uint64_t         records[RW_RECORDS];
    int              ops;
    int              read_us;
    int              write_us;
    int              think_us;
    atomic_int       active_readers;
    atomic_int       active_writers;
    atomic_int       max_readers;
    atomic_long      violations;
    atomic_long      inconsistent;
    atomic_int       waiting_readers;
    atomic_int       waiting_writers;
} rw_shared_t;

typedef struct {
    rw_shared_t *sh;
    bool         writer;
    int          index;
    int          monitor_id;
    long         done;
    long         contention;
    uint64_t     wait_total;
    uint64_t     wait_max;
} rw_worker_t;

static void publish(rw_shared_t *sh)
{
    monitor_set_gauge(0, "Readers inside", atomic_load(&sh->active_readers), 32);
    monitor_set_gauge(1, "Writers inside", atomic_load(&sh->active_writers), 1);
    monitor_set_gauge(2, "Readers waiting", atomic_load(&sh->waiting_readers), 32);
    monitor_set_gauge(3, "Writers waiting", atomic_load(&sh->waiting_writers), 16);
}

static void lock_shared(rw_worker_t *w)
{
    rw_shared_t *sh = w->sh;
    int rc = sh->kind == RW_LOCK_RWLOCK ? pthread_rwlock_tryrdlock(&sh->rw)
                                        : pthread_mutex_trylock(&sh->mtx);
    if (rc == 0)
        return;
    if (rc != EBUSY && rc != EAGAIN)
        TS_FATAL("try read lock failed: %d", rc);
    w->contention++;
    atomic_fetch_add(&sh->waiting_readers, 1);
    monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "waiting for READ lock");
    publish(sh);
    if (sh->kind == RW_LOCK_RWLOCK)
        TS_PT_CHECK(pthread_rwlock_rdlock(&sh->rw));
    else
        TS_PT_CHECK(pthread_mutex_lock(&sh->mtx));
    atomic_fetch_sub(&sh->waiting_readers, 1);
}

static void lock_exclusive(rw_worker_t *w)
{
    rw_shared_t *sh = w->sh;
    int rc = sh->kind == RW_LOCK_RWLOCK ? pthread_rwlock_trywrlock(&sh->rw)
                                        : pthread_mutex_trylock(&sh->mtx);
    if (rc == 0)
        return;
    if (rc != EBUSY)
        TS_FATAL("try write lock failed: %d", rc);
    w->contention++;
    atomic_fetch_add(&sh->waiting_writers, 1);
    monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "waiting for WRITE lock");
    publish(sh);
    if (sh->kind == RW_LOCK_RWLOCK)
        TS_PT_CHECK(pthread_rwlock_wrlock(&sh->rw));
    else
        TS_PT_CHECK(pthread_mutex_lock(&sh->mtx));
    atomic_fetch_sub(&sh->waiting_writers, 1);
}

static void unlock_any(rw_shared_t *sh)
{
    if (sh->kind == RW_LOCK_RWLOCK)
        TS_PT_CHECK(pthread_rwlock_unlock(&sh->rw));
    else
        TS_PT_CHECK(pthread_mutex_unlock(&sh->mtx));
}

static void do_read(rw_worker_t *w)
{
    rw_shared_t *sh = w->sh;
    int readers = atomic_fetch_add(&sh->active_readers, 1) + 1;
    ts_atomic_max_int(&sh->max_readers, readers);
    if (atomic_load(&sh->active_writers) != 0)
        atomic_fetch_add(&sh->violations, 1); /* reader together with a writer */
    monitor_set_state(w->monitor_id, TS_THREAD_CRITICAL, "READING (%d readers inside)", readers);
    publish(sh);

    uint64_t first = sh->records[0];
    if (sh->read_us > 0)
        ts_sleep_us((uint64_t)sh->read_us);
    bool consistent = true;
    for (int i = 0; i < RW_RECORDS; i++)
        if (sh->records[i] != sh->version || sh->records[i] != first)
            consistent = false;
    if (!consistent)
        atomic_fetch_add(&sh->inconsistent, 1);
    atomic_fetch_sub(&sh->active_readers, 1);
}

static void do_write(rw_worker_t *w)
{
    rw_shared_t *sh = w->sh;
    int writers = atomic_fetch_add(&sh->active_writers, 1) + 1;
    if (writers != 1 || atomic_load(&sh->active_readers) != 0)
        atomic_fetch_add(&sh->violations, 1); /* writer must be alone */
    uint64_t next = sh->version + 1;
    monitor_set_state(w->monitor_id, TS_THREAD_CRITICAL, "WRITING version %llu (exclusive)",
                      (unsigned long long)next);
    publish(sh);
    /* Update half, pause, update the rest: without exclusion a reader would
     * observe a half-written database. */
    for (int i = 0; i < RW_RECORDS / 2; i++)
        sh->records[i] = next;
    if (sh->write_us > 0)
        ts_sleep_us((uint64_t)sh->write_us);
    for (int i = RW_RECORDS / 2; i < RW_RECORDS; i++)
        sh->records[i] = next;
    sh->version = next;
    atomic_fetch_sub(&sh->active_writers, 1);
}

static void *rw_worker_main(void *p)
{
    rw_worker_t *w = p;
    rw_shared_t *sh = w->sh;
    logger_set_thread_name("%s-%02d", w->writer ? "Writer" : "Reader", w->index + 1);
    for (int i = 0; i < sh->ops; i++) {
        if (ts_cancel_requested())
            break;
        uint64_t t0 = ts_now_ns();
        if (w->writer)
            lock_exclusive(w);
        else
            lock_shared(w);
        uint64_t waited = ts_now_ns() - t0;
        w->wait_total += waited;
        if (waited > w->wait_max)
            w->wait_max = waited;
        monitor_add_wait(w->monitor_id, waited);
        if (w->writer)
            do_write(w);
        else
            do_read(w);
        unlock_any(sh);
        publish(sh);
        w->done++;
        monitor_add_ops(w->monitor_id, 1);
        monitor_add_progress(1);
        monitor_set_state(w->monitor_id, TS_THREAD_SLEEPING, "thinking");
        if (sh->think_us > 0)
            ts_sleep_us((uint64_t)sh->think_us);
    }
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "%ld %s", w->done,
                      w->writer ? "writes" : "reads");
    return NULL;
}

static int run_kind(const rw_config_t *cfg, rw_lock_kind_t kind, rw_run_t *out)
{
    memset(out, 0, sizeof *out);
    out->lock = kind;
    int n = cfg->readers + cfg->writers;
    rw_shared_t *sh = calloc(1, sizeof *sh);
    rw_worker_t *workers = calloc((size_t)n, sizeof *workers);
    pthread_t *tids = calloc((size_t)n, sizeof *tids);
    if (sh == NULL || workers == NULL || tids == NULL) {
        free(sh);
        free(workers);
        free(tids);
        return ENOMEM;
    }
    int rc = pthread_rwlock_init(&sh->rw, NULL);
    if (rc == 0 && (rc = pthread_mutex_init(&sh->mtx, NULL)) != 0)
        pthread_rwlock_destroy(&sh->rw);
    if (rc != 0) {
        free(sh);
        free(workers);
        free(tids);
        return rc;
    }
    sh->kind = kind;
    sh->ops = cfg->ops;
    sh->read_us = cfg->read_us;
    sh->write_us = cfg->write_us;
    sh->think_us = cfg->think_us;
    atomic_init(&sh->active_readers, 0);
    atomic_init(&sh->active_writers, 0);
    atomic_init(&sh->max_readers, 0);
    atomic_init(&sh->violations, 0);
    atomic_init(&sh->inconsistent, 0);
    atomic_init(&sh->waiting_readers, 0);
    atomic_init(&sh->waiting_writers, 0);

    LOG_INFO(MOD, "%s: %d readers, %d writers, %d ops each", rw_lock_name(kind), cfg->readers,
             cfg->writers, cfg->ops);
    /* Interleave creation so writers do not all start first or last. */
    int ri = 0, wi = 0, created = 0;
    uint64_t t0 = ts_now_ns();
    for (int i = 0; i < n; i++) {
        bool make_writer = (wi < cfg->writers) &&
                           (ri >= cfg->readers || (i % 4 == 1));
        rw_worker_t *w = &workers[i];
        w->sh = sh;
        w->writer = make_writer;
        w->index = make_writer ? wi++ : ri++;
        w->monitor_id = monitor_register(make_writer ? "writer" : "reader", "%s-%02d",
                                         make_writer ? "Writer" : "Reader", w->index + 1);
        rc = pthread_create(&tids[i], NULL, rw_worker_main, w);
        if (rc != 0) {
            LOG_ERROR(MOD, "pthread_create failed (%d)", rc);
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    out->elapsed_ns = ts_now_ns() - t0;

    for (int i = 0; i < created; i++) {
        rw_worker_t *w = &workers[i];
        if (w->writer) {
            out->writes += w->done;
            out->write_contention += w->contention;
            out->write_wait_total_ns += w->wait_total;
            if (w->wait_max > out->write_wait_max_ns)
                out->write_wait_max_ns = w->wait_max;
        } else {
            out->reads += w->done;
            out->read_contention += w->contention;
            out->read_wait_total_ns += w->wait_total;
            if (w->wait_max > out->read_wait_max_ns)
                out->read_wait_max_ns = w->wait_max;
        }
    }
    out->max_concurrent_readers = atomic_load(&sh->max_readers);
    out->violations = atomic_load(&sh->violations);
    out->inconsistent_reads = atomic_load(&sh->inconsistent);
    out->final_version = sh->version;
    out->throughput = out->elapsed_ns > 0
                          ? (double)(out->reads + out->writes) * 1e9 / (double)out->elapsed_ns
                          : 0;
    TS_PT_CHECK(pthread_rwlock_destroy(&sh->rw));
    TS_PT_CHECK(pthread_mutex_destroy(&sh->mtx));
    LOG_INFO(MOD, "%s: %ld reads, %ld writes, max %d concurrent readers, %.1f ms",
             rw_lock_name(kind), out->reads, out->writes, out->max_concurrent_readers,
             ts_ns_to_ms(out->elapsed_ns));
    free(sh);
    free(workers);
    free(tids);
    return rc;
}

int rw_run(const rw_config_t *cfg, rw_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (rw_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    rw_lock_kind_t kinds[2];
    int count = 0;
    if (cfg->lock == RW_LOCK_COMPARE) {
        kinds[count++] = RW_LOCK_RWLOCK;
        kinds[count++] = RW_LOCK_MUTEX;
    } else {
        kinds[count++] = cfg->lock;
    }
    uint64_t per = (uint64_t)(cfg->readers + cfg->writers) * (uint64_t)cfg->ops;
    monitor_set_progress(0, per * (uint64_t)count);
    for (int i = 0; i < count && !ts_cancel_requested(); i++) {
        monitor_set_status("lock: %s", rw_lock_name(kinds[i]));
        int rc = run_kind(cfg, kinds[i], &res->runs[res->count]);
        if (rc != 0)
            return rc;
        res->count++;
    }
    res->cancelled = ts_cancel_requested();
    monitor_set_status("finished");
    return 0;
}

void rw_report(const rw_config_t *cfg, const rw_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Configuration");
    report_kv(rep, "Readers / writers", "%d / %d", cfg->readers, cfg->writers);
    report_kv(rep, "Operations per thread", "%d", cfg->ops);
    report_kv(rep, "Read / write / think time", "%d / %d / %d us", cfg->read_us, cfg->write_us,
              cfg->think_us);
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Run cancelled: values are partial");

    report_header(rep, "Comparison");
    report_line(rep, RPT_TABLE_HEAD, "%-7s %6s %6s %7s %10s %10s %10s %10s %8s %9s", "LOCK",
                "READS", "WRITES", "MAXRD", "RDWAITavg", "RDWAITmax", "WRWAITavg", "WRWAITmax",
                "CONTEND", "TOTALms");
    for (int i = 0; i < res->count; i++) {
        const rw_run_t *r = &res->runs[i];
        double ravg = r->reads ? ts_ns_to_ms(r->read_wait_total_ns) / r->reads : 0;
        double wavg = r->writes ? ts_ns_to_ms(r->write_wait_total_ns) / r->writes : 0;
        report_line(rep, RPT_TABLE_ROW, "%-7s %6ld %6ld %7d %10.2f %10.2f %10.2f %10.2f %8ld %9.1f",
                    rw_lock_name(r->lock), r->reads, r->writes, r->max_concurrent_readers, ravg,
                    ts_ns_to_ms(r->read_wait_max_ns), wavg, ts_ns_to_ms(r->write_wait_max_ns),
                    r->read_contention + r->write_contention, ts_ns_to_ms(r->elapsed_ns));
    }
    report_line(rep, RPT_NOTE, "Times in ms. CONTEND = try*lock() returned EBUSY.");

    for (int i = 0; i < res->count; i++) {
        const rw_run_t *r = &res->runs[i];
        report_header(rep, "Self-checks (%s)", rw_lock_name(r->lock));
        report_check(rep, r->violations == 0, "exclusion rules respected (violations: %ld)",
                     r->violations);
        report_check(rep, r->inconsistent_reads == 0, "no reader saw a half-written database");
        report_check(rep, r->final_version == (uint64_t)r->writes,
                     "final version %llu equals number of writes",
                     (unsigned long long)r->final_version);
        if (r->lock == RW_LOCK_RWLOCK && cfg->readers > 1)
            report_line(rep, r->max_concurrent_readers > 1 ? RPT_GOOD : RPT_NOTE,
                        "up to %d readers read simultaneously", r->max_concurrent_readers);
        if (r->lock == RW_LOCK_MUTEX)
            report_line(rep, RPT_NOTE, "with a mutex readers are serialized (max %d inside)",
                        r->max_concurrent_readers);
        if (r->writes > 0 && r->reads > 0 && r->write_wait_max_ns > 4 * r->read_wait_max_ns)
            report_line(rep, RPT_WARN, "writers waited much longer than readers: possible "
                                       "writer starvation under this lock policy");
    }
    report_line(rep, RPT_NOTE, "POSIX does not specify reader/writer preference for "
                               "pthread_rwlock: fairness is NOT guaranteed.");
    report_line(rep, RPT_NOTE, "A continuous stream of readers can starve writers on a "
                               "reader-preferring implementation (and vice versa).");
}
