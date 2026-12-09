/*
 * condition_demo.c - Module 6: Condition Variables.
 *
 * Why a condition variable: a thread must wait until some state (the
 * PREDICATE, e.g. "tickets > 0") becomes true. Polling the state in a loop
 * would waste CPU; pthread_cond_wait() instead atomically releases the mutex
 * and puts the thread to sleep until another thread signals.
 *
 * The canonical pattern, used everywhere in this file:
 *
 *     pthread_mutex_lock(&m);
 *     while (!predicate)              <- WHILE, never IF
 *         pthread_cond_wait(&cv, &m); <- releases m while sleeping
 *     ... predicate is true here, m is held ...
 *     pthread_mutex_unlock(&m);
 *
 * The while loop is required because a wakeup does not guarantee that the
 * predicate is true: another thread may have consumed the state first
 * ("stolen" wakeup), a broadcast may wake more threads than needed, and
 * POSIX explicitly allows spurious wakeups.
 */
#include "condition_demo.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"

#include <stdatomic.h>
#include <stdlib.h>

#define MOD "CondVar"
#define POSITION_TIMEOUT_NS (5ULL * TS_NS_PER_SEC)

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  cv;        /* waiters sleep here                     */
    pthread_cond_t  main_cv;   /* main waits until waiters are in place  */
    clockid_t       cv_clock;
    clockid_t       main_clock;
    int             step_delay_ms;
    /* phase 1 (signal) */
    int  tickets;
    bool closed;
    int  taken;
    int  wakeups;
    int  false_wakeups1;
    /* phase 2 (broadcast) / phase 4 (false wakeups) */
    int      in_wait;
    bool     gate_open;
    int      woken;
    uint64_t open_ns;
    uint64_t max_latency;
    bool     ready;
    int      false_wakeups4;
    bool     violated;
    /* phase 3 (timeout) */
    bool flag3;
    bool timer_waiting;
    uint64_t signal_ns;
} cv_shared_t;

typedef struct {
    cv_shared_t *sh;
    int          index;
    int          monitor_id;
    int          phase;
} cv_waiter_t;

void cvdemo_default_config(cvdemo_config_t *cfg)
{
    cfg->waiters = 4;
    cfg->signals = 8;
    cfg->timeout_ms = 500;
    cfg->false_wakeups = 3;
    cfg->step_delay_ms = 80;
}

int cvdemo_validate(const cvdemo_config_t *cfg, char *err, size_t errlen)
{
    if (cfg->waiters < 1 || cfg->waiters > 32) {
        snprintf(err, errlen, "Số luồng chờ phải từ 1 đến 32");
        return EINVAL;
    }
    if (cfg->signals < 1 || cfg->signals > 1000) {
        snprintf(err, errlen, "Số tín hiệu phải từ 1 đến 1000");
        return EINVAL;
    }
    if (cfg->timeout_ms < 10 || cfg->timeout_ms > 10000) {
        snprintf(err, errlen, "Thời hạn phải từ 10 đến 10000 ms");
        return EINVAL;
    }
    if (cfg->false_wakeups < 0 || cfg->false_wakeups > 100) {
        snprintf(err, errlen, "Số lần đánh thức khi điều kiện sai phải từ 0 đến 100");
        return EINVAL;
    }
    if (cfg->step_delay_ms < 0 || cfg->step_delay_ms > 1000) {
        snprintf(err, errlen, "Độ trễ mỗi bước phải từ 0 đến 1000 ms");
        return EINVAL;
    }
    return 0;
}

/* Main thread helper (mutex held): wait until `expected` waiters are blocked
 * inside pthread_cond_wait(). A waiter increments in_wait while holding the
 * mutex and only releases it inside pthread_cond_wait(), so when the main
 * thread holds the mutex and sees in_wait == expected, they are all asleep. */
static bool wait_for_waiters(cv_shared_t *sh, int expected)
{
    uint64_t deadline = ts_now_ns() + POSITION_TIMEOUT_NS;
    while (sh->in_wait < expected) {
        uint64_t now = ts_now_ns();
        if (now >= deadline)
            return false;
        ts_cond_timedwait_ns(&sh->main_cv, &sh->lock, sh->main_clock, deadline - now);
    }
    return true;
}

/* ---------------- phase 1: pthread_cond_signal ---------------- */
static void *signal_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Chờ-%02d", w->index + 1);
    ts_lock(&sh->lock);
    for (;;) {
        while (sh->tickets == 0 && !sh->closed) {
            monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "Đang chờ vì hết vé");
            ts_cond_wait(&sh->cv, &sh->lock);
            sh->wakeups++;
            if (sh->tickets == 0 && !sh->closed)
                sh->false_wakeups1++; /* woke up but the predicate is still false */
        }
        if (sh->tickets == 0)
            break; /* closed and nothing left */
        sh->tickets--;
        sh->taken++;
        monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "Đã nhận một vé");
        monitor_add_ops(w->monitor_id, 1);
        LOG_DEBUG(MOD, "Được đánh thức và đã nhận một vé");
        ts_unlock(&sh->lock);
        ts_pause_ms((uint64_t)sh->step_delay_ms / 2); /* use the ticket outside the lock */
        ts_lock(&sh->lock);
    }
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "Xong giai đoạn 1");
    return NULL;
}

/* ---------------- phase 2: pthread_cond_broadcast ---------------- */
static void *broadcast_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Chờ-%02d", w->index + 1);
    ts_lock(&sh->lock);
    while (!sh->gate_open) {
        sh->in_wait++;
        ts_cond_signal(&sh->main_cv);
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "Đang chờ mở cổng");
        ts_cond_wait(&sh->cv, &sh->lock);
    }
    uint64_t latency = ts_now_ns() - sh->open_ns;
    if (latency > sh->max_latency)
        sh->max_latency = latency;
    sh->woken++;
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "Được đánh thức bởi tín hiệu chung (%.2f ms)",
                      ts_ns_to_ms(latency));
    return NULL;
}

/* ---------------- phase 4: false / spurious wakeups ---------------- */
static void *false_wakeup_waiter(void *p)
{
    cv_waiter_t *w = p;
    cv_shared_t *sh = w->sh;
    logger_set_thread_name("Chờ-%02d", w->index + 1);
    ts_lock(&sh->lock);
    while (!sh->ready) {
        sh->in_wait++;
        ts_cond_signal(&sh->main_cv);
        monitor_set_state(w->monitor_id, TS_THREAD_WAITING, "Đang chờ vì chưa sẵn sàng");
        ts_cond_wait(&sh->cv, &sh->lock);
        if (!sh->ready) {
            /* The while loop protects us: go back to sleep. With "if" instead
             * of "while" this thread would continue with ready == false. */
            sh->false_wakeups4++;
            monitor_set_state(w->monitor_id, TS_THREAD_RUNNING, "Đã thức nhưng điều kiện vẫn sai");
        }
    }
    if (!sh->ready)
        sh->violated = true; /* unreachable with the while loop */
    ts_unlock(&sh->lock);
    monitor_set_state(w->monitor_id, TS_THREAD_FINISHED, "Điều kiện đã đúng, tiếp tục");
    return NULL;
}

/* ---------------- phase 3: pthread_cond_timedwait ---------------- */
typedef struct {
    cv_shared_t *sh;
    int          monitor_id;
    uint64_t     timeout_ns;
    bool         expired;
    uint64_t     measured_ns;
} cv_timer_t;

static void *timed_waiter(void *p)
{
    cv_timer_t *t = p;
    cv_shared_t *sh = t->sh;
    logger_set_thread_name("Luồng chờ có hạn");
    ts_lock(&sh->lock);
    uint64_t t0 = ts_now_ns();
    struct timespec deadline;
    ts_deadline_after(sh->cv_clock, t->timeout_ns, &deadline);
    sh->timer_waiting = true;
    ts_cond_signal(&sh->main_cv);
    while (!sh->flag3) {
        monitor_set_state(t->monitor_id, TS_THREAD_WAITING, "cond_timedwait %.0f ms",
                          ts_ns_to_ms(t->timeout_ns));
        if (ts_cond_wait_until(&sh->cv, &sh->lock, sh->cv_clock, &deadline) == ETIMEDOUT &&
            !sh->flag3) {
            t->expired = true;
            break;
        }
    }
    t->measured_ns = (sh->flag3 ? sh->signal_ns : ts_now_ns()) - t0;
    ts_unlock(&sh->lock);
    monitor_set_state(t->monitor_id, TS_THREAD_FINISHED, "%s", t->expired ? "ETIMEDOUT" : "Đã nhận tín hiệu");
    return NULL;
}

/* Runs `count` threads of the given function and returns how many started. */
static int start_waiters(pthread_t *tids, cv_waiter_t *waiters, int count, cv_shared_t *sh,
                         void *(*fn)(void *), int phase)
{
    int created = 0;
    for (int i = 0; i < count; i++) {
        waiters[i].sh = sh;
        waiters[i].index = i;
        waiters[i].phase = phase;
        waiters[i].monitor_id = monitor_register("Chờ", "G%d-Chờ-%02d", phase, i + 1);
        if (pthread_create(&tids[i], NULL, fn, &waiters[i]) != 0) {
            LOG_ERROR(MOD, "pthread_create thất bại ở giai đoạn %d", phase);
            break;
        }
        created++;
    }
    return created;
}

int cvdemo_run(const cvdemo_config_t *cfg, cvdemo_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (cvdemo_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    cv_shared_t *sh = calloc(1, sizeof *sh);
    pthread_t *tids = calloc((size_t)cfg->waiters, sizeof *tids);
    cv_waiter_t *waiters = calloc((size_t)cfg->waiters, sizeof *waiters);
    if (sh == NULL || tids == NULL || waiters == NULL) {
        free(sh);
        free(tids);
        free(waiters);
        return ENOMEM;
    }
    TS_PT_CHECK(pthread_mutex_init(&sh->lock, NULL));
    TS_PT_CHECK(ts_cond_init_clock(&sh->cv, &sh->cv_clock));
    TS_PT_CHECK(ts_cond_init_clock(&sh->main_cv, &sh->main_clock));
    sh->step_delay_ms = cfg->step_delay_ms;
    res->monotonic_clock = sh->cv_clock == CLOCK_MONOTONIC;
    uint64_t t_start = ts_now_ns();
    monitor_set_progress(0, 4);
    int n = cfg->waiters;

    /* ===== Phase 1: signal wakes ONE waiter per ticket ===== */
    monitor_set_status("Giai đoạn 1/4: mỗi vé đánh thức một luồng bằng pthread_cond_signal()");
    LOG_INFO(MOD, "Giai đoạn 1: %d luồng chờ, phát %d vé qua pthread_cond_signal", n, cfg->signals);
    int created = start_waiters(tids, waiters, n, sh, signal_waiter, 1);
    if (created != n)
        res->phase_errors++;
    for (int i = 0; i < cfg->signals; i++) {
        if (!ts_pause_ms((uint64_t)cfg->step_delay_ms))
            break;
        ts_lock(&sh->lock);
        sh->tickets++;
        res->tickets_sent++;
        monitor_set_gauge(0, "Số vé còn lại", sh->tickets, cfg->signals);
        ts_cond_signal(&sh->cv); /* wake exactly one waiter (if any) */
        ts_unlock(&sh->lock);
    }
    ts_lock(&sh->lock);
    sh->closed = true;           /* always release the waiters, even when cancelled */
    ts_cond_broadcast(&sh->cv);
    ts_unlock(&sh->lock);
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    res->tickets_taken = sh->taken;
    res->signal_wakeups = sh->wakeups;
    res->signal_false_wakeups = sh->false_wakeups1;
    monitor_add_progress(1);

    /* ===== Phase 2: broadcast wakes ALL waiters ===== */
    if (!ts_cancel_requested()) {
        monitor_set_status("Giai đoạn 2/4: mở cổng cho tất cả bằng pthread_cond_broadcast()");
        LOG_INFO(MOD, "Giai đoạn 2: đánh thức %d luồng", n);
        sh->in_wait = 0;
        created = start_waiters(tids, waiters, n, sh, broadcast_waiter, 2);
        res->broadcast_waiters = created;
        if (created != n)
            res->phase_errors++;
        ts_lock(&sh->lock);
        if (!wait_for_waiters(sh, created))
            res->phase_errors++;
        ts_unlock(&sh->lock);
        ts_pause_ms((uint64_t)cfg->step_delay_ms * 3);
        ts_lock(&sh->lock);
        sh->gate_open = true;
        sh->open_ns = ts_now_ns();
        ts_cond_broadcast(&sh->cv); /* every waiter wakes up */
        ts_unlock(&sh->lock);
        for (int i = 0; i < created; i++)
            TS_PT_CHECK(pthread_join(tids[i], NULL));
        res->broadcast_woken = sh->woken;
        res->broadcast_latency_max_ns = sh->max_latency;
    }
    monitor_add_progress(1);

    /* ===== Phase 3: timed wait (expire, then succeed) ===== */
    if (!ts_cancel_requested()) {
        monitor_set_status("Giai đoạn 3/4: chờ có thời hạn bằng pthread_cond_timedwait()");
        LOG_INFO(MOD, "Giai đoạn 3: chờ %d ms khi không có tín hiệu", cfg->timeout_ms);
        cv_timer_t timer = { sh, monitor_register("Định giờ", "Chờ hạn A"),
                             (uint64_t)cfg->timeout_ms * TS_NS_PER_MS, false, 0 };
        pthread_t tid;
        if (pthread_create(&tid, NULL, timed_waiter, &timer) == 0) {
            TS_PT_CHECK(pthread_join(tid, NULL));
            res->timeout_expired = timer.expired;
            res->timeout_requested_ns = timer.timeout_ns;
            res->timeout_measured_ns = timer.measured_ns;
        } else {
            res->phase_errors++;
        }
        cv_timer_t timer2 = { sh, monitor_register("Định giờ", "Chờ hạn B"),
                              (uint64_t)cfg->timeout_ms * TS_NS_PER_MS, false, 0 };
        ts_lock(&sh->lock);
        sh->timer_waiting = false;
        if (pthread_create(&tid, NULL, timed_waiter, &timer2) == 0) {
            while (!sh->timer_waiting)
                ts_cond_wait(&sh->main_cv, &sh->lock);
            sh->signal_ns = ts_now_ns();
            sh->flag3 = true;
            ts_cond_broadcast(&sh->cv); /* signalled before the deadline */
            ts_unlock(&sh->lock);
            TS_PT_CHECK(pthread_join(tid, NULL));
            res->signalled_before_deadline = !timer2.expired && timer2.measured_ns < timer2.timeout_ns;
            res->signalled_after_ns = timer2.measured_ns;
        } else {
            ts_unlock(&sh->lock);
            res->phase_errors++;
        }
    }
    monitor_add_progress(1);

    /* ===== Phase 4: wakeups with a false predicate ===== */
    res->predicate_always_true_on_exit = true;
    if (!ts_cancel_requested()) {
        monitor_set_status("Giai đoạn 4/4: luồng thức khi điều kiện vẫn sai");
        LOG_INFO(MOD, "Giai đoạn 4: phát %d tín hiệu chung khi chưa sẵn sàng", cfg->false_wakeups);
        sh->in_wait = 0;
        sh->ready = false;
        created = start_waiters(tids, waiters, n, sh, false_wakeup_waiter, 4);
        if (created != n)
            res->phase_errors++;
        ts_lock(&sh->lock);
        for (int f = 0; f < cfg->false_wakeups; f++) {
            if (!wait_for_waiters(sh, created)) {
                res->phase_errors++;
                break;
            }
            sh->in_wait = 0;
            ts_cond_broadcast(&sh->cv); /* predicate NOT changed: false wakeups */
            res->false_broadcasts++;
            monitor_set_gauge(1, "Tín hiệu khi điều kiện sai", res->false_broadcasts, cfg->false_wakeups);
            ts_unlock(&sh->lock);
            bool keep_going = ts_pause_ms((uint64_t)cfg->step_delay_ms);
            ts_lock(&sh->lock);
            if (!keep_going)
                break;
        }
        wait_for_waiters(sh, created);
        sh->ready = true;            /* now make the predicate true */
        ts_cond_broadcast(&sh->cv);
        ts_unlock(&sh->lock);
        for (int i = 0; i < created; i++)
            TS_PT_CHECK(pthread_join(tids[i], NULL));
        res->false_wakeups_observed = sh->false_wakeups4;
        res->predicate_always_true_on_exit = !sh->violated;
    }
    monitor_add_progress(1);

    res->elapsed_ns = ts_now_ns() - t_start;
    res->cancelled = ts_cancel_requested();
    TS_PT_CHECK(pthread_cond_destroy(&sh->cv));
    TS_PT_CHECK(pthread_cond_destroy(&sh->main_cv));
    TS_PT_CHECK(pthread_mutex_destroy(&sh->lock));
    free(sh);
    free(tids);
    free(waiters);
    monitor_set_status("Hoàn tất");
    return 0;
}

void cvdemo_report(const cvdemo_config_t *cfg, const cvdemo_result_t *res, ts_report_t *rep)
{
    report_header(rep, "Cấu hình");
    report_kv(rep, "Số luồng chờ mỗi giai đoạn", "%d", cfg->waiters);
    report_kv(rep, "Đồng hồ dùng để chờ có hạn", "%s", res->monotonic_clock
                                                     ? "CLOCK_MONOTONIC (condattr_setclock)"
                                                     : "CLOCK_REALTIME (mặc định)");
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Đã hủy, một số giai đoạn chưa chạy");

    report_header(rep, "Giai đoạn 1 - pthread_cond_signal()");
    report_kv(rep, "Số vé đã phát / đã nhận", "%d / %d", res->tickets_sent, res->tickets_taken);
    report_kv(rep, "Số lần thức sau khi chờ", "%d", res->signal_wakeups);
    report_kv(rep, "Số lần thức khi điều kiện sai", "%d", res->signal_false_wakeups);
    report_check(rep, res->tickets_taken == res->tickets_sent,
                 "Mỗi vé được nhận đúng một lần");

    if (res->broadcast_waiters > 0) {
        report_header(rep, "Giai đoạn 2 - pthread_cond_broadcast()");
        report_kv(rep, "Số luồng đã thức", "%d / %d", res->broadcast_woken, res->broadcast_waiters);
        report_kv(rep, "Độ trễ đánh thức lớn nhất", "%.3f ms", ts_ns_to_ms(res->broadcast_latency_max_ns));
        report_check(rep, res->broadcast_woken == res->broadcast_waiters,
                     "Một tín hiệu chung đã đánh thức toàn bộ luồng chờ");
    }
    if (res->timeout_requested_ns > 0) {
        report_header(rep, "Giai đoạn 3 - pthread_cond_timedwait()");
        report_kv(rep, "Thời hạn yêu cầu", "%.1f ms", ts_ns_to_ms(res->timeout_requested_ns));
        report_kv(rep, "Thời gian chờ đo được", "%.1f ms", ts_ns_to_ms(res->timeout_measured_ns));
        report_check(rep, res->timeout_expired &&
                              res->timeout_measured_ns >= res->timeout_requested_ns,
                     "Hàm chờ trả về ETIMEDOUT sau thời hạn");
        report_check(rep, res->signalled_before_deadline,
                     "Lần chờ thứ hai nhận tín hiệu sau %.1f ms, trước thời hạn",
                     ts_ns_to_ms(res->signalled_after_ns));
    }
    if (res->false_broadcasts > 0 || cfg->false_wakeups == 0) {
        report_header(rep, "Giai đoạn 4 - thức khi điều kiện vẫn sai");
        report_kv(rep, "Số lần báo hiệu mà trạng thái vẫn giữ nguyên", "%d", res->false_broadcasts);
        report_kv(rep, "Số lần thức khi điều kiện sai", "%d (chủ động tạo %d)", res->false_wakeups_observed,
                  res->false_broadcasts * cfg->waiters);
        report_check(rep, res->predicate_always_true_on_exit,
                     "Vòng while buộc luồng tiếp tục chờ khi điều kiện còn sai");
        report_line(rep, RPT_NOTE, "Ví dụ mô phỏng việc thức ngoài dự kiến bằng cách phát tín hiệu chung khi điều kiện vẫn sai.");
    }
    if (res->phase_errors > 0)
        report_check(rep, false, "%d lỗi khởi tạo hoặc đồng bộ luồng chờ", res->phase_errors);
    report_line(rep, RPT_NOTE, "Giữ mutex và kiểm tra lại điều kiện trong vòng while sau mỗi lần pthread_cond_wait().");
    report_line(rep, RPT_NOTE, "Luồng chờ ngủ trong nhân đến khi có tín hiệu nên không tốn CPU để kiểm tra liên tục.");
}
