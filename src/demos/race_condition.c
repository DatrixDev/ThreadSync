/*
 * race_condition.c - Module 3: Race Condition Demonstration.
 *
 * How lost updates happen (load/store mode):
 *     Thread A: v = load(x)        (reads 41)
 *     Thread B: v = load(x)        (reads 41)
 *     Thread A: store(x, v + 1)    (writes 42)
 *     Thread B: store(x, v + 1)    (writes 42)  -> one increment is lost
 * Each load and store is a C11 atomic operation (no undefined behaviour),
 * but the read-modify-write sequence is not atomic. An optional
 * sched_yield() between load and store widens the window so that the effect
 * is also visible on a single-CPU virtual machine. The numbers shown are the
 * real values observed: nothing is simulated or adjusted.
 */
#include "race_condition.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "Race"

static const char *const MODE_NAMES[] = { "compare", "load/store (unsync)", "mutex",
                                          "atomic RMW", "UNSAFE plain (UB)" };
static const char *const SCENARIO_NAMES[] = { "shared counter", "inventory", "bank balance" };

const char *race_mode_name(race_mode_t mode)
{
    if ((int)mode < 0 || mode > RACE_MODE_UNSAFE_UB)
        return "?";
    return MODE_NAMES[mode];
}

const char *race_scenario_name(race_scenario_t scenario)
{
    if ((int)scenario < 0 || scenario > RACE_BANK)
        return "?";
    return SCENARIO_NAMES[scenario];
}

void race_default_config(race_config_t *cfg)
{
    cfg->scenario = RACE_COUNTER;
    cfg->mode = RACE_MODE_COMPARE;
    cfg->threads = 4;
    cfg->iterations = 100000;
    cfg->yield_every = 64;
}

int race_validate(const race_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->threads < 2 || cfg->threads > TS_MAX_DEMO_THREADS) {
        snprintf(err, errlen, "threads must be in [2, %d]", TS_MAX_DEMO_THREADS);
        return EINVAL;
    }
    if (cfg->iterations < 1 || cfg->iterations > 10000000L) {
        snprintf(err, errlen, "iterations must be in [1, 10000000]");
        return EINVAL;
    }
    if (cfg->yield_every < 0 || cfg->yield_every > 1000000) {
        snprintf(err, errlen, "yield_every must be in [0, 1000000]");
        return EINVAL;
    }
    if ((int)cfg->scenario < 0 || cfg->scenario > RACE_BANK || (int)cfg->mode < 0 ||
        cfg->mode > RACE_MODE_UNSAFE_UB) {
        snprintf(err, errlen, "unknown scenario or mode");
        return EINVAL;
    }
    if (cfg->mode == RACE_MODE_UNSAFE_UB && cfg->scenario != RACE_COUNTER) {
        snprintf(err, errlen, "the unsafe experiment is only available for the counter");
        return EINVAL;
    }
    return 0;
}

typedef struct {
    race_scenario_t  scenario;
    race_mode_t      mode;
    long             iterations;
    int              yield_every;
    atomic_llong    *shared_atomic;   /* load/store and atomic modes      */
    long long       *shared_plain;    /* mutex mode: protected by `lock`  */
    pthread_mutex_t *lock;
    ts_gate_t       *gate;
    int              monitor_id;
    long long        successes;       /* inventory: items this thread sold */
} race_worker_t;

/* Deterministic bank operation i: deposit then withdraw the same amount. */
static long long bank_delta(long i)
{
    long long amount = 10 + (i / 2) % 7;
    return (i % 2 == 0) ? amount : -amount;
}

static inline bool window_yield(const race_worker_t *w, long i)
{
    return w->yield_every > 0 && (i % w->yield_every) == 0;
}

static void *race_worker(void *p)
{
    race_worker_t *w = p;
    monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "waiting at start gate");
    ts_gate_wait(w->gate); /* all racers start together: maximal overlap */
    monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "%s", race_mode_name(w->mode));

    long report_every = w->iterations / 20 > 0 ? w->iterations / 20 : 1;
    for (long i = 0; i < w->iterations; i++) {
        switch (w->scenario) {
        case RACE_COUNTER:
            if (w->mode == RACE_MODE_LOADSTORE) {
                long long v = atomic_load_explicit(w->shared_atomic, memory_order_relaxed);
                if (window_yield(w, i))
                    sched_yield(); /* another thread may run between load and store */
                atomic_store_explicit(w->shared_atomic, v + 1, memory_order_relaxed);
            } else if (w->mode == RACE_MODE_MUTEX) {
                TS_PT_CHECK(pthread_mutex_lock(w->lock));
                (*w->shared_plain)++; /* critical section */
                TS_PT_CHECK(pthread_mutex_unlock(w->lock));
            } else {
                atomic_fetch_add_explicit(w->shared_atomic, 1, memory_order_relaxed);
            }
            break;

        case RACE_INVENTORY: /* check-then-act: sell one item if in stock */
            if (w->mode == RACE_MODE_LOADSTORE) {
                long long stock = atomic_load_explicit(w->shared_atomic, memory_order_relaxed);
                if (stock > 0) {
                    if (window_yield(w, i))
                        sched_yield();
                    atomic_store_explicit(w->shared_atomic, stock - 1, memory_order_relaxed);
                    w->successes++;
                }
            } else if (w->mode == RACE_MODE_MUTEX) {
                TS_PT_CHECK(pthread_mutex_lock(w->lock));
                if (*w->shared_plain > 0) {
                    (*w->shared_plain)--;
                    w->successes++;
                }
                TS_PT_CHECK(pthread_mutex_unlock(w->lock));
            } else {
                /* Compare-and-swap loop: decrement only if the value did not
                 * change since we read it. */
                long long stock = atomic_load_explicit(w->shared_atomic, memory_order_relaxed);
                while (stock > 0 && !atomic_compare_exchange_weak_explicit(
                                        w->shared_atomic, &stock, stock - 1,
                                        memory_order_relaxed, memory_order_relaxed)) {
                }
                if (stock > 0)
                    w->successes++;
            }
            break;

        case RACE_BANK: {
            long long delta = bank_delta(i);
            if (w->mode == RACE_MODE_LOADSTORE) {
                long long bal = atomic_load_explicit(w->shared_atomic, memory_order_relaxed);
                if (window_yield(w, i))
                    sched_yield();
                atomic_store_explicit(w->shared_atomic, bal + delta, memory_order_relaxed);
            } else if (w->mode == RACE_MODE_MUTEX) {
                TS_PT_CHECK(pthread_mutex_lock(w->lock));
                *w->shared_plain += delta;
                TS_PT_CHECK(pthread_mutex_unlock(w->lock));
            } else {
                atomic_fetch_add_explicit(w->shared_atomic, delta, memory_order_relaxed);
            }
            break;
        }
        }
        if ((i + 1) % report_every == 0) {
            monitor_add_ops(w->monitor_id, (uint64_t)report_every);
            monitor_add_progress((uint64_t)report_every);
            if (ts_cancel_requested())
                break;
        }
    }
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "done");
    return NULL;
}

static int run_one_mode(const race_config_t *cfg, race_mode_t mode, race_run_t *out)
{
    memset(out, 0, sizeof *out);
    out->mode = mode;
    int n = cfg->threads;
    long long total_ops = (long long)n * cfg->iterations;

    if (mode == RACE_MODE_UNSAFE_UB) {
        LOG_WARN(MOD, "running the UNSAFE experiment: plain variable, undefined behaviour");
        out->expected = total_ops;
        out->actual = race_unsafe_counter(n, cfg->iterations, cfg->yield_every,
                                          &out->elapsed_ms);
        out->lost = out->expected - out->actual;
        if (out->lost < 0)
            out->lost = -out->lost;
        out->error_rate = (double)out->lost / (double)out->expected;
        out->consistent = out->lost == 0;
        return 0;
    }

    long long initial = 0;
    long long expected = 0;
    switch (cfg->scenario) {
    case RACE_COUNTER:
        initial = 0;
        expected = total_ops;
        break;
    case RACE_INVENTORY:
        initial = total_ops / 2 > 0 ? total_ops / 2 : 1; /* demand = 2 x supply */
        expected = initial;                               /* items that can be sold */
        break;
    case RACE_BANK: {
        initial = 1000000;
        long long per_thread = 0;
        for (long i = 0; i < cfg->iterations; i++)
            per_thread += bank_delta(i);
        expected = initial + per_thread * n;
        break;
    }
    }
    out->initial = initial;
    out->expected = expected;

    atomic_llong shared_atomic;
    atomic_init(&shared_atomic, initial);
    long long shared_plain = initial;
    pthread_mutex_t lock;
    TS_PT_CHECK(pthread_mutex_init(&lock, NULL));
    ts_gate_t gate;
    TS_PT_CHECK(ts_gate_init(&gate));

    race_worker_t *workers = calloc((size_t)n, sizeof *workers);
    pthread_t *tids = calloc((size_t)n, sizeof *tids);
    if (workers == NULL || tids == NULL) {
        free(workers);
        free(tids);
        ts_gate_destroy(&gate);
        pthread_mutex_destroy(&lock);
        return ENOMEM;
    }
    int created = 0;
    int rc = 0;
    for (int i = 0; i < n; i++) {
        race_worker_t *w = &workers[i];
        w->scenario = cfg->scenario;
        w->mode = mode;
        w->iterations = cfg->iterations;
        w->yield_every = cfg->yield_every;
        w->shared_atomic = &shared_atomic;
        w->shared_plain = &shared_plain;
        w->lock = &lock;
        w->gate = &gate;
        w->monitor_id = monitor_register("racer", "Racer-%02d", i + 1);
        rc = pthread_create(&tids[i], NULL, race_worker, w);
        if (rc != 0) {
            LOG_ERROR(MOD, "pthread_create failed (%d)", rc);
            break;
        }
        created++;
    }
    uint64_t t0 = ts_now_ns();
    ts_gate_open(&gate);
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    out->elapsed_ms = ts_ns_to_ms(ts_now_ns() - t0);

    long long final_value =
        (mode == RACE_MODE_MUTEX) ? shared_plain : (long long)atomic_load(&shared_atomic);
    long long sold = 0;
    for (int i = 0; i < created; i++)
        sold += workers[i].successes;

    switch (cfg->scenario) {
    case RACE_COUNTER:
    case RACE_BANK:
        out->actual = final_value;
        out->lost = expected - final_value;
        if (out->lost < 0)
            out->lost = -out->lost;
        out->error_rate = (double)out->lost / (double)total_ops;
        out->consistent = out->lost == 0;
        break;
    case RACE_INVENTORY:
        out->actual = sold;
        out->successful_ops = sold;
        out->lost = sold - initial; /* items sold that never existed */
        if (out->lost < 0)
            out->lost = -out->lost;
        out->error_rate = (double)out->lost / (double)initial;
        /* invariant: sold + remaining stock == initial stock, stock == 0 */
        out->consistent = (sold + final_value == initial) && final_value == 0;
        out->initial = initial;
        break;
    }
    if (cfg->scenario == RACE_INVENTORY)
        LOG_INFO(MOD, "[%s] sold %lld of %lld items, final stock %lld", race_mode_name(mode),
                 sold, initial, final_value);
    else
        LOG_INFO(MOD, "[%s] expected %lld, actual %lld, lost %lld", race_mode_name(mode),
                 out->expected, out->actual, out->lost);

    free(workers);
    free(tids);
    ts_gate_destroy(&gate);
    TS_PT_CHECK(pthread_mutex_destroy(&lock));
    return rc;
}

int race_run(const race_config_t *cfg, race_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (race_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->scenario = cfg->scenario;
    race_mode_t modes[3];
    int count = 0;
    if (cfg->mode == RACE_MODE_COMPARE) {
        modes[count++] = RACE_MODE_LOADSTORE;
        modes[count++] = RACE_MODE_MUTEX;
        modes[count++] = RACE_MODE_ATOMIC;
    } else {
        modes[count++] = cfg->mode;
    }
    uint64_t per_mode = (uint64_t)cfg->threads * (uint64_t)cfg->iterations;
    monitor_set_progress(0, per_mode * (uint64_t)count);
    for (int i = 0; i < count && !ts_cancel_requested(); i++) {
        monitor_set_status("%s: %s", race_scenario_name(cfg->scenario), race_mode_name(modes[i]));
        int rc = run_one_mode(cfg, modes[i], &res->runs[res->count]);
        if (rc != 0)
            return rc;
        res->count++;
    }
    res->cancelled = ts_cancel_requested();
    monitor_set_status("finished");
    return 0;
}

void race_report(const race_config_t *cfg, const race_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Cau hinh");
    report_kv(rep, "Tinh huong", "%s", race_scenario_name(cfg->scenario));
    report_kv(rep, "Thread x thao tac", "%d x %ld", cfg->threads, cfg->iterations);
    if (cfg->yield_every > 0)
        report_kv(rep, "Khoang tranh chap", "sched_yield() between load and store every %d ops",
                  cfg->yield_every);
    else
        report_kv(rep, "Khoang tranh chap", "none (natural preemption only)");
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Run cancelled: values are partial");

    report_header(rep, "Ket qua");
    if (cfg->scenario == RACE_INVENTORY)
        report_line(rep, RPT_TABLE_HEAD, "%-20s %10s %10s %10s %9s %10s", "MODE", "STOCK",
                    "SOLD", "OVERSOLD", "ERROR %", "TIME ms");
    else
        report_line(rep, RPT_TABLE_HEAD, "%-20s %14s %14s %10s %9s %10s", "MODE", "EXPECTED",
                    "ACTUAL", "LOST", "ERROR %", "TIME ms");
    for (int i = 0; i < res->count; i++) {
        const race_run_t *r = &res->runs[i];
        if (cfg->scenario == RACE_INVENTORY)
            report_line(rep, RPT_TABLE_ROW, "%-20s %10lld %10lld %10lld %9.3f %10.2f",
                        race_mode_name(r->mode), r->initial, r->actual, r->lost,
                        r->error_rate * 100.0, r->elapsed_ms);
        else
            report_line(rep, RPT_TABLE_ROW, "%-20s %14lld %14lld %10lld %9.3f %10.2f",
                        race_mode_name(r->mode), r->expected, r->actual, r->lost,
                        r->error_rate * 100.0, r->elapsed_ms);
    }

    report_header(rep, "Giai thich");
    for (int i = 0; i < res->count && !res->cancelled; i++) {
        const race_run_t *r = &res->runs[i];
        switch (r->mode) {
        case RACE_MODE_LOADSTORE:
            if (r->lost > 0)
                report_line(rep, RPT_WARN, "load/store: %lld updates lost - race condition "
                                           "observed", r->lost);
            else
                report_line(rep, RPT_NOTE, "load/store: no loss observed in this run (the race "
                                           "is timing dependent; raise threads/iterations)");
            break;
        case RACE_MODE_MUTEX:
            report_check(rep, r->consistent, "mutex: result exact (%lld)", r->actual);
            break;
        case RACE_MODE_ATOMIC:
            report_check(rep, r->consistent, "atomic RMW: result exact (%lld)", r->actual);
            break;
        case RACE_MODE_UNSAFE_UB:
            report_line(rep, RPT_WARN, "UNSAFE experiment: %lld lost. This is a real data race "
                                       "(undefined behaviour): any result is possible.",
                        r->lost);
            break;
        default:
            break;
        }
    }
    report_line(rep, RPT_NOTE, "Lost update = two threads read the same old value and both "
                               "write old+1.");
    report_line(rep, RPT_NOTE, "Fix 1: mutex makes read-modify-write a critical section.");
    report_line(rep, RPT_NOTE, "Fix 2: atomic_fetch_add / compare-and-swap do it in one "
                               "indivisible step.");
}
