/*
 * semaphore_demo.c - Module 5: Semaphore Synchronization.
 *
 * A counting semaphore initialised to R represents R free resources:
 *   sem_wait()  -> take one resource (blocks while the count is 0)
 *   sem_post()  -> give it back (wakes one blocked thread)
 * The semaphore only COUNTS free resources; WHICH concrete unit a thread
 * gets is decided under a separate mutex (slot table). After sem_wait()
 * succeeds a free slot is guaranteed to exist; the code checks it anyway and
 * counts any inconsistency as an error.
 */
#include "semaphore_demo.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Semaphore"

void semdemo_default_config(semdemo_config_t *cfg)
{
    cfg->threads = 10;
    cfg->resources = 3;
    cfg->rounds = 3;
    cfg->hold_ms = 120;
    cfg->think_ms = 40;
}

int semdemo_validate(const semdemo_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->threads < 1 || cfg->threads > TS_MAX_DEMO_THREADS) {
        snprintf(err, errlen, "threads must be in [1, %d]", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->resources < 1 || cfg->resources > TS_MAX_RESOURCES) {
        snprintf(err, errlen, "resources must be in [1, %d]", TS_MAX_RESOURCES);
        return EINVAL;
    }
    if (cfg->rounds < 1 || cfg->rounds > 1000) {
        snprintf(err, errlen, "rounds must be in [1, 1000]");
        return EINVAL;
    }
    if (cfg->hold_ms < 0 || cfg->hold_ms > 5000 || cfg->think_ms < 0 || cfg->think_ms > 5000) {
        snprintf(err, errlen, "hold/think time must be in [0, 5000] ms");
        return EINVAL;
    }
    return 0;
}

typedef struct {
    sem_t           sem;          /* counts free resources              */
    pthread_mutex_t slot_lock;    /* protects slot_owner / slot_uses    */
    int             slot_owner[TS_MAX_RESOURCES]; /* logical id, 0 = free */
    long            slot_uses[TS_MAX_RESOURCES];
    int             resources;
    int             threads;
    int             rounds;
    int             hold_ms;
    int             think_ms;
    atomic_int      active;
    atomic_int      waiting;
    atomic_int      max_active;
    atomic_int      max_waiting;
    atomic_long     slot_errors;
    atomic_llong    busy_ns;
} sem_shared_t;

typedef struct {
    sem_shared_t *sh;
    int           id;
    int           monitor_id;
    long          acquisitions;
    long          immediate;
    long          contended;
    uint64_t      wait_total;
    uint64_t      wait_max;
} sem_worker_t;

/* Publishes "R0:T03 R1:free ..." lines (6 resources per line). Called with
 * slot_lock held; the monitor lock is a leaf lock, so this order is safe. */
static void publish_view_locked(sem_shared_t *sh)
{
    for (int line = 0; line * 6 < sh->resources; line++) {
        char text[TS_MONITOR_NOTE_LEN];
        size_t pos = 0;
        text[0] = '\0';
        for (int r = line * 6; r < sh->resources && r < line * 6 + 6; r++) {
            int n;
            if (sh->slot_owner[r] != 0)
                n = snprintf(text + pos, sizeof text - pos, "R%d:T%02d  ", r, sh->slot_owner[r]);
            else
                n = snprintf(text + pos, sizeof text - pos, "R%d:free ", r);
            if (n < 0 || (size_t)n >= sizeof text - pos)
                break;
            pos += (size_t)n;
        }
        monitor_set_note(line, "%s", text);
    }
}

static void publish_gauges(sem_shared_t *sh)
{
    int active = atomic_load(&sh->active);
    int waiting = atomic_load(&sh->waiting);
    monitor_set_gauge(0, "Available resources", sh->resources - active, sh->resources);
    monitor_set_gauge(1, "Active threads", active, sh->resources);
    monitor_set_gauge(2, "Waiting threads", waiting, sh->threads);
    int sv = -1;
    if (sem_getvalue(&sh->sem, &sv) == 0)
        monitor_set_gauge(3, "sem_getvalue()", sv < 0 ? 0 : sv, sh->resources);
}

static void *sem_worker(void *p)
{
    sem_worker_t *w = p;
    sem_shared_t *sh = w->sh;
    logger_set_thread_name("Thread-%02d", w->id);
    for (int round = 0; round < sh->rounds; round++) {
        if (ts_cancel_requested())
            break;
        uint64_t t0 = ts_now_ns();
        /* Try first without blocking to measure contention. */
        if (sem_trywait(&sh->sem) == 0) {
            w->immediate++;
        } else {
            if (errno != EAGAIN && errno != EINTR)
                TS_FATAL("sem_trywait failed: errno %d", errno);
            w->contended++;
            int nw = atomic_fetch_add(&sh->waiting, 1) + 1;
            ts_atomic_max_int(&sh->max_waiting, nw);
            monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "sem_wait(): no free resource");
            publish_gauges(sh);
            ts_sem_wait(&sh->sem); /* blocks until another thread calls sem_post() */
            atomic_fetch_sub(&sh->waiting, 1);
        }
        uint64_t waited = ts_now_ns() - t0;
        w->wait_total += waited;
        if (waited > w->wait_max)
            w->wait_max = waited;
        monitor_add_wait(w->monitor_id, waited);

        int now_active = atomic_fetch_add(&sh->active, 1) + 1;
        ts_atomic_max_int(&sh->max_active, now_active);

        int slot = -1;
        ts_lock(&sh->slot_lock);
        for (int r = 0; r < sh->resources; r++) {
            if (sh->slot_owner[r] == 0) {
                slot = r;
                sh->slot_owner[r] = w->id;
                sh->slot_uses[r]++;
                break;
            }
        }
        publish_view_locked(sh);
        ts_unlock(&sh->slot_lock);
        if (slot < 0)
            atomic_fetch_add(&sh->slot_errors, 1);

        w->acquisitions++;
        monitor_set_state(w->monitor_id, TS_THREAD_CRITICAL, "using resource R%d", slot);
        publish_gauges(sh);
        LOG_DEBUG(MOD, "acquired resource R%d after %.2f ms", slot, ts_ns_to_ms(waited));
        uint64_t b0 = ts_now_ns();
        ts_pause_ms((uint64_t)sh->hold_ms); /* simulated use of the resource */
        atomic_fetch_add(&sh->busy_ns, (long long)(ts_now_ns() - b0));

        ts_lock(&sh->slot_lock);
        if (slot >= 0)
            sh->slot_owner[slot] = 0;
        publish_view_locked(sh);
        ts_unlock(&sh->slot_lock);
        atomic_fetch_sub(&sh->active, 1);
        ts_sem_post(&sh->sem); /* release: one waiting thread may proceed */
        publish_gauges(sh);
        monitor_add_ops(w->monitor_id, 1);
        monitor_add_progress(1);

        monitor_set_state(w->monitor_id, TS_THREAD_SLEEPING, "thinking");
        ts_pause_ms((uint64_t)sh->think_ms);
    }
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "%ld uses", w->acquisitions);
    return NULL;
}

int semdemo_run(const semdemo_config_t *cfg, semdemo_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (semdemo_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->threads = cfg->threads;
    res->resources = cfg->resources;
    res->expected_acquisitions = (long)cfg->threads * cfg->rounds;

    sem_shared_t *sh = calloc(1, sizeof *sh);
    sem_worker_t *workers = calloc((size_t)cfg->threads, sizeof *workers);
    pthread_t *tids = calloc((size_t)cfg->threads, sizeof *tids);
    if (sh == NULL || workers == NULL || tids == NULL) {
        free(sh);
        free(workers);
        free(tids);
        return ENOMEM;
    }
    /* pshared = 0: the semaphore is shared between threads of this process. */
    if (sem_init(&sh->sem, 0, (unsigned)cfg->resources) != 0) {
        int e = errno;
        LOG_ERROR(MOD, "sem_init failed: errno %d", e);
        free(sh);
        free(workers);
        free(tids);
        return e;
    }
    int rc = pthread_mutex_init(&sh->slot_lock, NULL);
    if (rc != 0) {
        sem_destroy(&sh->sem);
        free(sh);
        free(workers);
        free(tids);
        return rc;
    }
    sh->resources = cfg->resources;
    sh->threads = cfg->threads;
    sh->rounds = cfg->rounds;
    sh->hold_ms = cfg->hold_ms;
    sh->think_ms = cfg->think_ms;
    atomic_init(&sh->active, 0);
    atomic_init(&sh->waiting, 0);
    atomic_init(&sh->max_active, 0);
    atomic_init(&sh->max_waiting, 0);
    atomic_init(&sh->slot_errors, 0);
    atomic_init(&sh->busy_ns, 0);

    monitor_set_progress(0, (uint64_t)res->expected_acquisitions);
    monitor_set_status("%d threads competing for %d resources", cfg->threads, cfg->resources);
    LOG_INFO(MOD, "%d threads, %d resources, %d rounds each", cfg->threads, cfg->resources,
             cfg->rounds);
    publish_gauges(sh);
    ts_lock(&sh->slot_lock);
    publish_view_locked(sh);
    ts_unlock(&sh->slot_lock);

    uint64_t t0 = ts_now_ns();
    int created = 0;
    for (int i = 0; i < cfg->threads; i++) {
        workers[i].sh = sh;
        workers[i].id = i + 1;
        workers[i].monitor_id = monitor_register("sem", "Thread-%02d", i + 1);
        rc = pthread_create(&tids[i], NULL, sem_worker, &workers[i]);
        if (rc != 0) {
            LOG_ERROR(MOD, "pthread_create failed (%d)", rc);
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    res->elapsed_ns = ts_now_ns() - t0;

    for (int i = 0; i < created; i++) {
        res->acquisitions += workers[i].acquisitions;
        res->immediate += workers[i].immediate;
        res->contended += workers[i].contended;
        res->wait_ns_total += workers[i].wait_total;
        if (workers[i].wait_max > res->wait_ns_max)
            res->wait_ns_max = workers[i].wait_max;
    }
    res->max_concurrent = atomic_load(&sh->max_active);
    res->max_waiting = atomic_load(&sh->max_waiting);
    res->slot_errors = atomic_load(&sh->slot_errors);
    res->busy_ns_total = (uint64_t)atomic_load(&sh->busy_ns);
    for (int r = 0; r < cfg->resources; r++)
        res->slot_uses[r] = sh->slot_uses[r];
    res->limit_respected = res->max_concurrent <= cfg->resources && res->slot_errors == 0;
    if (res->elapsed_ns > 0)
        res->utilization = (double)res->busy_ns_total /
                           ((double)cfg->resources * (double)res->elapsed_ns);
    res->cancelled = ts_cancel_requested();

    int final_value = -1;
    sem_getvalue(&sh->sem, &final_value);
    if (final_value != cfg->resources)
        LOG_WARN(MOD, "semaphore value at the end is %d (expected %d)", final_value,
                 cfg->resources);
    if (sem_destroy(&sh->sem) != 0)
        LOG_ERROR(MOD, "sem_destroy failed: errno %d", errno);
    TS_PT_CHECK(pthread_mutex_destroy(&sh->slot_lock));
    LOG_INFO(MOD, "max concurrent %d / %d, utilization %.1f %%", res->max_concurrent,
             cfg->resources, res->utilization * 100.0);
    monitor_set_status("finished");
    free(sh);
    free(workers);
    free(tids);
    return rc;
}

int semdemo_self_test(char *msg, size_t len)
{
    sem_t s;
    if (sem_init(&s, 0, 2) != 0) {
        snprintf(msg, len, "sem_init failed (errno %d)", errno);
        return errno;
    }
    int failures = 0;
    if (sem_trywait(&s) != 0) failures++;
    if (sem_trywait(&s) != 0) failures++;
    errno = 0;
    if (sem_trywait(&s) == 0 || errno != EAGAIN) failures++; /* must report EAGAIN */
    if (sem_post(&s) != 0) failures++;
    int v = -1;
    if (sem_getvalue(&s, &v) != 0 || v != 1) failures++;
    if (sem_wait(&s) != 0) failures++;
    if (sem_post(&s) != 0 || sem_post(&s) != 0) failures++;
    if (sem_destroy(&s) != 0) failures++;
    if (failures == 0)
        snprintf(msg, len, "sem_init/trywait/wait/post/getvalue/destroy OK");
    else
        snprintf(msg, len, "%d semaphore checks failed", failures);
    return failures == 0 ? 0 : EIO;
}

void semdemo_report(const semdemo_config_t *cfg, const semdemo_result_t *res, ts_report_t *rep)
{
    char buf[48];
    report_header(rep, "Configuration");
    report_kv(rep, "Threads", "%d", cfg->threads);
    report_kv(rep, "Resources (sem_init value)", "%d", cfg->resources);
    report_kv(rep, "Uses per thread", "%d", cfg->rounds);
    report_kv(rep, "Hold / think time", "%d ms / %d ms", cfg->hold_ms, cfg->think_ms);
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Run cancelled: values are partial");

    report_header(rep, "Results");
    report_kv(rep, "Acquisitions", "%ld / %ld", res->acquisitions, res->expected_acquisitions);
    report_kv(rep, "Immediate (sem_trywait ok)", "%ld", res->immediate);
    report_kv(rep, "Had to wait (sem_wait)", "%ld", res->contended);
    report_kv(rep, "Maximum concurrent access", "%d (limit %d)", res->max_concurrent,
              cfg->resources);
    report_kv(rep, "Maximum waiting threads", "%d", res->max_waiting);
    double avg = res->acquisitions > 0 ? ts_ns_to_ms(res->wait_ns_total) / res->acquisitions : 0;
    report_kv(rep, "Average / max wait", "%.2f ms / %.2f ms", avg, ts_ns_to_ms(res->wait_ns_max));
    report_kv(rep, "Resource utilization", "%.1f %%", res->utilization * 100.0);
    ts_format_duration(res->elapsed_ns, buf, sizeof buf);
    report_kv(rep, "Total time", "%s", buf);
    for (int r = 0; r < cfg->resources; r++)
        report_kv(rep, r == 0 ? "Uses per resource" : "", "R%d: %ld", r, res->slot_uses[r]);

    report_header(rep, "Self-checks");
    report_check(rep, res->limit_respected, "never more than %d threads used resources at once",
                 cfg->resources);
    report_check(rep, res->slot_errors == 0, "a free resource unit always existed after "
                                             "sem_wait()");
    if (!res->cancelled)
        report_check(rep, res->acquisitions == res->expected_acquisitions,
                     "every thread completed all its uses");
    report_line(rep, RPT_NOTE, "Semaphore value = number of free resources; sem_wait() "
                               "blocks at 0, sem_post() wakes a waiter.");
    report_line(rep, RPT_NOTE, "A mutex is a lock with an owner; a semaphore is a counter "
                               "without an owner.");
}
