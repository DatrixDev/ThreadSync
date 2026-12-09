/*
 * deadlock.c - Module 9: Deadlock Detection and Prevention.
 *
 * Resource registry (protected by reg_lock):
 *     holder[r]      = index of the thread holding resource r, or -1
 *     waiting_for[t] = resource thread t is blocked on, or -1
 * Update order guarantees the registry never shows a false edge:
 *     acquire: set waiting_for -> lock the mutex -> set holder, clear waiting
 *     release: clear holder (registry) -> unlock the mutex
 * reg_lock is never held while a resource mutex is being locked, so the
 * registry itself can never take part in a deadlock.
 *
 * Wait-for Graph: edge T -> U when waiting_for[T] = r and holder[r] = U.
 * The watchdog rebuilds the graph every 50 ms and runs a DFS cycle search. A
 * cycle seen in two consecutive scans is reported as a deadlock (a genuine
 * deadlock is persistent; the second scan filters transient states).
 *
 * Recovery (DETECT strategy): the watchdog chooses a victim in the cycle and
 * sets its abort flag. The victim is waiting in pthread_mutex_timedlock()
 * with 50 ms slices; at the next slice it notices the flag, gives up the
 * wait and unlocks the resource IT owns. No thread ever unlocks a mutex it
 * does not own and pthread_cancel() is never used.
 */
#include "deadlock.h"

#include "logger.h"
#include "monitor.h"
#include "platform.h"
#include "runtime.h"
#include "sync_utils.h"
#include "workloads.h"

#include <stdatomic.h>
#include <stdlib.h>

#if TS_HAVE_FORK
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define MOD "Deadlock"
#define DL_SLICE_MS 50
#define DL_SCAN_MS 50

static const char *const STRATEGY_NAMES[] = { "detect", "ordering", "trylock", "timeout",
                                              "process" };

const char *dl_strategy_name(dl_strategy_t strategy)
{
    if ((int)strategy < 0 || strategy > DL_PROCESS)
        return "?";
    return STRATEGY_NAMES[strategy];
}

void dl_default_config(dl_config_t *cfg)
{
    cfg->strategy = DL_DETECT;
    cfg->threads = 3;
    cfg->rounds = 3;
    cfg->hold_ms = 100;
    cfg->watchdog_ms = 2000;
    cfg->timeout_ms = 150;
}

int dl_validate(const dl_config_t *cfg, char *err, size_t errlen)
{
    if ((int)cfg->strategy < 0 || cfg->strategy > DL_PROCESS) {
        snprintf(err, errlen, "Chiến lược không hợp lệ");
        return EINVAL;
    }
    if (cfg->threads < 2 || cfg->threads > DL_MAX_NODES) {
        snprintf(err, errlen, "Số luồng phải từ 2 đến %d", DL_MAX_NODES);
        return EINVAL;
    }
    if (cfg->rounds < 1 || cfg->rounds > 100) {
        snprintf(err, errlen, "Số vòng phải từ 1 đến 100");
        return EINVAL;
    }
    if (cfg->hold_ms < 0 || cfg->hold_ms > 2000) {
        snprintf(err, errlen, "Thời gian giữ khóa phải từ 0 đến 2000 ms");
        return EINVAL;
    }
    if (cfg->watchdog_ms < 100 || cfg->watchdog_ms > 10000) {
        snprintf(err, errlen, "Thời hạn giám sát phải từ 100 đến 10000 ms");
        return EINVAL;
    }
    if (cfg->timeout_ms < 10 || cfg->timeout_ms > 5000) {
        snprintf(err, errlen, "Thời hạn chờ khóa phải từ 10 đến 5000 ms");
        return EINVAL;
    }
    return 0;
}

/* ===================== Wait-for Graph ===================== */

void dl_wfg_init(dl_wfg_t *g, int n)
{
    memset(g, 0, sizeof *g);
    g->n = n < 0 ? 0 : (n > DL_MAX_NODES ? DL_MAX_NODES : n);
}

void dl_wfg_add_edge(dl_wfg_t *g, int from, int to)
{
    if (from >= 0 && from < g->n && to >= 0 && to < g->n)
        g->edge[from][to] = 1;
}

enum { WHITE = 0, GRAY = 1, BLACK = 2 };

/* Classic DFS: a GRAY node is on the current recursion stack, so an edge to
 * a GRAY node closes a cycle. */
static int dfs_cycle(const dl_wfg_t *g, int u, int *color, int *parent, int *cycle, int max_len)
{
    color[u] = GRAY;
    for (int v = 0; v < g->n; v++) {
        if (!g->edge[u][v])
            continue;
        if (color[v] == WHITE) {
            parent[v] = u;
            int len = dfs_cycle(g, v, color, parent, cycle, max_len);
            if (len > 0)
                return len;
        } else if (color[v] == GRAY) {
            int tmp[DL_MAX_NODES];
            int k = 0;
            for (int x = u; x != v && k < DL_MAX_NODES; x = parent[x])
                tmp[k++] = x;
            if (k < DL_MAX_NODES)
                tmp[k++] = v;
            if (k > max_len)
                return 0;
            for (int i = 0; i < k; i++) /* reverse: v -> ... -> u -> v */
                cycle[i] = tmp[k - 1 - i];
            return k;
        }
    }
    color[u] = BLACK;
    return 0;
}

int dl_wfg_find_cycle(const dl_wfg_t *g, int *cycle, int max_len)
{
    int color[DL_MAX_NODES] = { 0 };
    int parent[DL_MAX_NODES];
    for (int i = 0; i < DL_MAX_NODES; i++)
        parent[i] = -1;
    for (int s = 0; s < g->n; s++) {
        if (color[s] != WHITE)
            continue;
        int len = dfs_cycle(g, s, color, parent, cycle, max_len);
        if (len > 0)
            return len;
    }
    return 0;
}

/* ===================== shared state ===================== */

typedef struct {
    dl_config_t     cfg;
    int             n;
    pthread_mutex_t res[DL_MAX_NODES];
    pthread_mutex_t reg_lock;
    int             holder[DL_MAX_NODES];
    int             waiting_for[DL_MAX_NODES];
    atomic_bool     abort_req[DL_MAX_NODES];
    atomic_bool     stop_watchdog;
    atomic_bool     stop_all;
    ts_barrier_t    barrier;
    int             monitor_ids[DL_MAX_NODES];
    int             watchdog_monitor_id;
    atomic_long     rounds_done;
    atomic_long     retries;
    atomic_long     timeouts;
    atomic_long     aborts;
    uint64_t        start_ns;
    /* written by the watchdog only, read by main after joining it */
    int             detections;
    int             victims;
    int             cycle[DL_MAX_NODES];
    int             cycle_len;
    char            cycle_text[200];
    uint64_t        first_detect_ns;
} dl_shared_t;

typedef struct {
    dl_shared_t *s;
    int          index;
    uint64_t     rng;
} dl_thread_t;

static void publish_view(dl_shared_t *s)
{
    int holder[DL_MAX_NODES];
    int waiting[DL_MAX_NODES];
    ts_lock(&s->reg_lock);
    memcpy(holder, s->holder, sizeof holder);
    memcpy(waiting, s->waiting_for, sizeof waiting);
    ts_unlock(&s->reg_lock);
    for (int r = 0; r < s->n; r++) {
        char waiters[48] = "";
        size_t pos = 0;
        for (int t = 0; t < s->n; t++) {
            if (waiting[t] == r) {
                int k = snprintf(waiters + pos, sizeof waiters - pos, " T%d", t + 1);
                if (k > 0 && (size_t)k < sizeof waiters - pos)
                    pos += (size_t)k;
            }
        }
        if (holder[r] >= 0)
            monitor_set_note(r, "R%d: T%d giữ | chờ:%s", r + 1, holder[r] + 1,
                             pos ? waiters : " -");
        else
            monitor_set_note(r, "R%d: rảnh | chờ:%s", r + 1, pos ? waiters : " -");
    }
}

static void reg_set_waiting(dl_shared_t *s, int t, int r)
{
    ts_lock(&s->reg_lock);
    s->waiting_for[t] = r;
    ts_unlock(&s->reg_lock);
    publish_view(s);
}

static void reg_acquired(dl_shared_t *s, int t, int r)
{
    ts_lock(&s->reg_lock);
    s->waiting_for[t] = -1;
    s->holder[r] = t;
    ts_unlock(&s->reg_lock);
    publish_view(s);
}

static void reg_stop_waiting(dl_shared_t *s, int t)
{
    ts_lock(&s->reg_lock);
    s->waiting_for[t] = -1;
    ts_unlock(&s->reg_lock);
    publish_view(s);
}

static void release_resource(dl_shared_t *s, int t, int r)
{
    ts_lock(&s->reg_lock);
    if (s->holder[r] == t)
        s->holder[r] = -1; /* registry first ... */
    ts_unlock(&s->reg_lock);
    TS_PT_CHECK(pthread_mutex_unlock(&s->res[r])); /* ... then the owner unlocks */
    publish_view(s);
}

static bool should_stop(dl_shared_t *s)
{
    return ts_cancel_requested() || atomic_load(&s->stop_all);
}

/* Plain blocking acquisition (ORDERING strategy). */
static void acquire_blocking(dl_shared_t *s, int t, int r)
{
    reg_set_waiting(s, t, r);
    TS_PT_CHECK(pthread_mutex_lock(&s->res[r]));
    reg_acquired(s, t, r);
}

/* Blocking acquisition that the watchdog can abort (DETECT strategy). The
 * thread stays logically WAITING for r during the whole loop. */
static int acquire_abortable(dl_shared_t *s, int t, int r)
{
    reg_set_waiting(s, t, r);
    for (;;) {
        struct timespec deadline;
        ts_deadline_after(CLOCK_REALTIME, DL_SLICE_MS * TS_NS_PER_MS, &deadline);
        int rc = pthread_mutex_timedlock(&s->res[r], &deadline);
        if (rc == 0) {
            reg_acquired(s, t, r);
            return 0;
        }
        if (rc != ETIMEDOUT)
            TS_FATAL("pthread_mutex_timedlock thất bại: %d", rc);
        if (atomic_load(&s->abort_req[t]) || should_stop(s)) {
            reg_stop_waiting(s, t);
            return ECANCELED;
        }
    }
}

/* TIMEOUT strategy: give up after timeout_ms. */
static int acquire_timed(dl_shared_t *s, int t, int r, int timeout_ms)
{
    reg_set_waiting(s, t, r);
    struct timespec deadline;
    ts_deadline_after(CLOCK_REALTIME, (uint64_t)timeout_ms * TS_NS_PER_MS, &deadline);
    int rc = pthread_mutex_timedlock(&s->res[r], &deadline);
    if (rc == 0) {
        reg_acquired(s, t, r);
        return 0;
    }
    if (rc != ETIMEDOUT)
        TS_FATAL("pthread_mutex_timedlock thất bại: %d", rc);
    reg_stop_waiting(s, t);
    return ETIMEDOUT;
}

/* TRYLOCK strategy: never blocks, so it never creates a wait-for edge. */
static int acquire_try(dl_shared_t *s, int t, int r)
{
    int rc = pthread_mutex_trylock(&s->res[r]);
    if (rc == 0) {
        reg_acquired(s, t, r);
        return 0;
    }
    if (rc != EBUSY)
        TS_FATAL("pthread_mutex_trylock thất bại: %d", rc);
    return EBUSY;
}

static void *philosopher_main(void *p)
{
    dl_thread_t *th = p;
    dl_shared_t *s = th->s;
    int t = th->index;
    int mid = s->monitor_ids[t];
    const dl_config_t *cfg = &s->cfg;
    logger_set_thread_name("T%d", t + 1);
    int left = t;
    int right = (t + 1) % s->n;
    bool passed_barrier = false;

    for (int round = 0; round < cfg->rounds;) {
        if (should_stop(s))
            break;
        int first = left;
        int second = right;
        if (cfg->strategy == DL_ORDERING && first > second) {
            /* Resource ordering: always lock the lower index first. This
             * breaks the CIRCULAR WAIT condition. */
            first = right;
            second = left;
        }

        /* ---- first resource ---- */
        monitor_set_state(mid, TS_THREAD_WAITING, "Yêu cầu R%d", first + 1);
        if (cfg->strategy == DL_DETECT) {
            if (acquire_abortable(s, t, first) != 0) {
                if (should_stop(s))
                    break;
                atomic_store(&s->abort_req[t], false);
                continue;
            }
        } else {
            acquire_blocking(s, t, first);
        }
        monitor_set_state(mid, TS_THREAD_CRITICAL, "Đang giữ R%d", first + 1);
        LOG_DEBUG(MOD, "Đang giữ R%d", first + 1);
        ts_pause_ms((uint64_t)cfg->hold_ms);

        if (cfg->strategy == DL_DETECT && !passed_barrier) {
            /* Every thread now holds its left resource: when they all request
             * the right one the circular wait is guaranteed. */
            passed_barrier = true;
            if (ts_barrier_wait(&s->barrier, 3000) != 0) {
                atomic_store(&s->stop_all, true);
                release_resource(s, t, first);
                break;
            }
        }

        /* ---- second resource ---- */
        int rc = 0;
        monitor_set_state(mid, TS_THREAD_WAITING, "Giữ R%d, chờ R%d", first + 1,
                          second + 1);
        switch (cfg->strategy) {
        case DL_DETECT:
            rc = acquire_abortable(s, t, second);
            break;
        case DL_ORDERING:
            acquire_blocking(s, t, second);
            break;
        case DL_TRYLOCK:
            rc = acquire_try(s, t, second);
            if (rc != 0)
                atomic_fetch_add(&s->retries, 1);
            break;
        case DL_TIMEOUT:
            rc = acquire_timed(s, t, second, cfg->timeout_ms);
            if (rc != 0)
                atomic_fetch_add(&s->timeouts, 1);
            break;
        default:
            break;
        }

        if (rc != 0) {
            /* Back off: release what we hold (breaks HOLD AND WAIT), wait a
             * random time so the threads do not retry in lock-step, retry. */
            release_resource(s, t, first);
            if (cfg->strategy == DL_DETECT) {
                if (should_stop(s))
                    break;
                atomic_store(&s->abort_req[t], false);
                atomic_fetch_add(&s->aborts, 1);
                monitor_set_state(mid, TS_THREAD_ABORTED, "Luồng phục hồi đã nhả R%d, đang thử lại",
                                  first + 1);
                LOG_WARN(MOD, "Chọn T%d để phục hồi: đã nhả R%d và sẽ thử lại", t + 1,
                         first + 1);
            } else {
                monitor_set_state(mid, TS_THREAD_SLEEPING, "R%d bận: đã nhả R%d, chờ thử lại",
                                  second + 1, first + 1);
                LOG_DEBUG(MOD, "Không lấy được R%d: đã nhả R%d và lùi thời điểm thử", second + 1,
                          first + 1);
            }
            uint64_t backoff = 5 + ts_rng_range(&th->rng, (uint64_t)cfg->hold_ms + 20);
            ts_pause_ms(backoff);
            continue;
        }

        monitor_set_state(mid, TS_THREAD_CRITICAL, "Giữ R%d và R%d, đang làm việc", first + 1,
                          second + 1);
        ts_pause_ms((uint64_t)cfg->hold_ms);
        release_resource(s, t, second);
        release_resource(s, t, first);
        round++;
        atomic_fetch_add(&s->rounds_done, 1);
        monitor_add_ops(mid, 1);
        monitor_add_progress(1);
        monitor_set_state(mid, TS_THREAD_SLEEPING, "Xong vòng %d, đang nghỉ", round);
        ts_pause_ms((uint64_t)cfg->hold_ms / 2 + ts_rng_range(&th->rng, 20));
    }
    monitor_set_state(mid, TS_THREAD_FINISHED, "Hoàn tất");
    return NULL;
}

/* ===================== watchdog: Wait-for Graph scanner ===================== */

static void describe_cycle(dl_shared_t *s, const int *cycle, int len, const int *waiting)
{
    size_t pos = 0;
    s->cycle_text[0] = '\0';
    for (int i = 0; i < len && pos < sizeof s->cycle_text; i++) {
        int k = snprintf(s->cycle_text + pos, sizeof s->cycle_text - pos, "T%d -(R%d)-> ",
                         cycle[i] + 1, waiting[cycle[i]] + 1);
        if (k < 0)
            break;
        pos += (size_t)k;
    }
    if (pos < sizeof s->cycle_text)
        snprintf(s->cycle_text + pos, sizeof s->cycle_text - pos, "T%d", cycle[0] + 1);
}

static void *watchdog_main(void *p)
{
    dl_shared_t *s = p;
    logger_set_thread_name("Luồng giám sát");
    unsigned last_signature = 0;
    int confirmations = 0;
    int pending_victim = -1;
    monitor_set_state(s->watchdog_monitor_id, TS_THREAD_RUNNING, "Đang kiểm tra đồ thị chờ");

    while (!atomic_load(&s->stop_watchdog)) {
        /* Periodic scan interval of the monitor thread (not used to
         * synchronize anything: all shared data is read under reg_lock). */
        ts_sleep_ms(DL_SCAN_MS);
        int holder[DL_MAX_NODES];
        int waiting[DL_MAX_NODES];
        ts_lock(&s->reg_lock);
        memcpy(holder, s->holder, sizeof holder);
        memcpy(waiting, s->waiting_for, sizeof waiting);
        ts_unlock(&s->reg_lock);

        if (pending_victim >= 0 && !atomic_load(&s->abort_req[pending_victim]))
            pending_victim = -1; /* the victim reacted */

        dl_wfg_t g;
        dl_wfg_init(&g, s->n);
        int edges = 0;
        for (int t = 0; t < s->n; t++) {
            int r = waiting[t];
            if (r >= 0 && holder[r] >= 0 && holder[r] != t) {
                dl_wfg_add_edge(&g, t, holder[r]);
                edges++;
            }
        }
        int cycle[DL_MAX_NODES];
        int len = dl_wfg_find_cycle(&g, cycle, DL_MAX_NODES);
        monitor_set_gauge(0, "Cạnh trong đồ thị chờ", edges, s->n);
        monitor_set_gauge(1, "Số lần bế tắc", s->detections, 10);
        if (len == 0) {
            confirmations = 0;
            last_signature = 0;
            monitor_set_note(s->n, "Đồ thị chờ chưa có chu trình");
            continue;
        }
        unsigned signature = 0;
        for (int i = 0; i < len; i++)
            signature |= 1U << cycle[i];
        confirmations = (signature == last_signature) ? confirmations + 1 : 1;
        last_signature = signature;
        if (confirmations < 2 || pending_victim >= 0)
            continue;

        /* Confirmed circular wait. */
        s->detections++;
        memcpy(s->cycle, cycle, (size_t)len * sizeof cycle[0]);
        s->cycle_len = len;
        describe_cycle(s, cycle, len, waiting);
        if (s->first_detect_ns == 0)
            s->first_detect_ns = ts_now_ns() - s->start_ns;
        monitor_set_note(s->n, "CHU TRÌNH: %s", s->cycle_text);
        LOG_WARN(MOD, "Phát hiện chờ vòng: %s", s->cycle_text);
        monitor_set_state(s->watchdog_monitor_id, TS_THREAD_RUNNING, "Phát hiện chu trình gồm %d luồng",
                          len);
        confirmations = 0;
        last_signature = 0;

        if (s->cfg.strategy == DL_DETECT) {
            int victim = cycle[0];
            for (int i = 1; i < len; i++)
                if (cycle[i] > victim)
                    victim = cycle[i]; /* policy: highest logical id */
            atomic_store(&s->abort_req[victim], true);
            pending_victim = victim;
            s->victims++;
            LOG_WARN(MOD, "Yêu cầu T%d nhả tài nguyên để phục hồi", victim + 1);
        } else {
            LOG_INFO(MOD, "Chiến lược %s sẽ tự phá vòng chờ này",
                     dl_strategy_name(s->cfg.strategy));
        }
    }
    monitor_set_state(s->watchdog_monitor_id, TS_THREAD_FINISHED, "Phát hiện %d lần bế tắc",
                      s->detections);
    return NULL;
}

/* ===================== PROCESS strategy (isolated child) ===================== */

#if TS_HAVE_FORK
static void child_log_line(dl_result_t *res, long pid, const char *line)
{
    if (res->child_lines < (int)TS_ARRAY_LEN(res->child_log))
        ts_strlcpy(res->child_log[res->child_lines], line, sizeof res->child_log[0]);
    res->child_lines++;
    LOG_INFO(MOD, "[tiến trình con %ld] %s", pid, line);
    monitor_set_note(res->child_lines % TS_MONITOR_MAX_NOTES, "Tiến trình con: %s", line);
}

static int run_process_strategy(const dl_config_t *cfg, dl_result_t *res)
{
    res->process_supported = true;
    int fds[2];
    if (pipe(fds) != 0)
        return errno;
    char hold_arg[16];
    snprintf(hold_arg, sizeof hold_arg, "%d", cfg->hold_ms);
    const char *self = runtime_argv0();
    int mid = monitor_register("Cha", "Luồng giám sát");
    monitor_set_state(mid, TS_THREAD_RUNNING, "Tạo tiến trình con riêng bằng fork và exec");
    fflush(NULL);

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(fds[0]);
        close(fds[1]);
        return e;
    }
    if (pid == 0) {
        /* Child: only async-signal-safe calls until exec (the parent is
         * multi-threaded). The exec'd program is a fresh single process. */
        close(fds[0]);
        if (fds[1] != STDOUT_FILENO) {
            if (dup2(fds[1], STDOUT_FILENO) < 0)
                _exit(126);
            close(fds[1]);
        }
        char *const args[] = { (char *)self, (char *)"--internal-deadlock-child", hold_arg, NULL };
        execvp(self, args);
        _exit(127);
    }
    close(fds[1]);
    res->process_ran = true;
    res->child_pid = (long)pid;
    LOG_INFO(MOD, "Tiến trình con %ld bắt đầu, thời hạn giám sát %d ms", (long)pid, cfg->watchdog_ms);
    monitor_set_state(mid, TS_THREAD_WAITING, "Đang giám sát tiến trình con %ld", (long)pid);

    uint64_t start = ts_now_ns();
    uint64_t deadline = start + (uint64_t)cfg->watchdog_ms * TS_NS_PER_MS;
    char buf[512];
    size_t used = 0;
    bool waiting1 = false, waiting2 = false;
    for (;;) {
        uint64_t now = ts_now_ns();
        if (now >= deadline || ts_cancel_requested())
            break;
        uint64_t left_ms = (deadline - now) / TS_NS_PER_MS + 1;
        struct pollfd pfd = { fds[0], POLLIN, 0 };
        int pr = poll(&pfd, 1, left_ms > 100 ? 100 : (int)left_ms);
        monitor_set_progress((ts_now_ns() - start) / TS_NS_PER_MS, (uint64_t)cfg->watchdog_ms);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            continue;
        ssize_t n = read(fds[0], buf + used, sizeof buf - 1 - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break; /* EOF: the child exited */
        used += (size_t)n;
        buf[used] = '\0';
        char *line = buf;
        char *nl;
        while ((nl = strchr(line, '\n')) != NULL) {
            *nl = '\0';
            waiting1 |= strncmp(line, "T1 chờ M2 ", sizeof "T1 chờ M2 " - 1) == 0;
            waiting2 |= strncmp(line, "T2 chờ M1 ", sizeof "T2 chờ M1 " - 1) == 0;
            child_log_line(res, (long)pid, line);
            line = nl + 1;
        }
        size_t rest = used - (size_t)(line - buf);
        memmove(buf, line, rest);
        used = rest;
        if (used >= sizeof buf - 1) { /* overlong line: flush it */
            buf[used] = '\0';
            child_log_line(res, (long)pid, buf);
            used = 0;
        }
    }

    int status = 0;
    pid_t w;
    do {
        w = waitpid(pid, &status, WNOHANG);
    } while (w < 0 && errno == EINTR);
    if (w == 0) {
        LOG_WARN(MOD, "Tiến trình con %ld ngừng tiến triển trong %d ms, phát hiện bế tắc và gửi SIGKILL",
                 (long)pid, cfg->watchdog_ms);
        kill(pid, SIGKILL); /* the only way to end a process stuck in a real deadlock */
        do {
            w = waitpid(pid, &status, 0);
        } while (w < 0 && errno == EINTR);
    }
    int wait_error = w < 0 ? errno : 0;
    close(fds[0]);
    if (wait_error)
        return wait_error;
    if (WIFEXITED(status))
        res->child_exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        res->child_exit_code = 128 + WTERMSIG(status);
    res->child_killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
    res->deadlock_formed = res->child_killed && !ts_cancel_requested() &&
                           ts_now_ns() >= deadline && waiting1 && waiting2;
    res->detections = res->deadlock_formed ? 1 : 0;
    monitor_set_state(mid, TS_THREAD_FINISHED, "Tiến trình con %s", res->child_killed ? "đã bị dừng" : "đã thoát");
    return res->deadlock_formed || ts_cancel_requested() ? 0 : EIO;
}
#endif

/* Entry point of the child process: two threads, two mutexes, opposite
 * order, plain pthread_mutex_lock(). The handshake makes the deadlock
 * certain: each thread holds its first mutex before requesting the second. */
typedef struct {
    pthread_mutex_t *first;
    pthread_mutex_t *second;
    const char      *name;
    const char      *first_name;
    const char      *second_name;
    int              hold_ms;
    ts_barrier_t    *barrier;
} child_thread_t;

static void *child_thread_main(void *p)
{
    child_thread_t *c = p;
    TS_PT_CHECK(pthread_mutex_lock(c->first));
    printf("%s đã khóa %s\n", c->name, c->first_name);
    fflush(stdout);
    if (ts_barrier_wait(c->barrier, 5000) != 0) {
        TS_PT_CHECK(pthread_mutex_unlock(c->first));
        return NULL;
    }
    ts_sleep_ms((uint64_t)c->hold_ms);
    printf("%s chờ %s (luồng kia đang giữ)\n", c->name, c->second_name);
    fflush(stdout);
    TS_PT_CHECK(pthread_mutex_lock(c->second)); /* blocks forever: deadlock */
    printf("%s đã lấy được %s (chưa xảy ra bế tắc)\n", c->name, c->second_name);
    fflush(stdout);
    TS_PT_CHECK(pthread_mutex_unlock(c->second));
    TS_PT_CHECK(pthread_mutex_unlock(c->first));
    return NULL;
}

int dl_child_main(int hold_ms)
{
    pthread_mutex_t m1 = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_t m2 = PTHREAD_MUTEX_INITIALIZER;
    ts_barrier_t barrier;
    if (ts_barrier_init(&barrier, 2) != 0)
        return 2;
    printf("Tiến trình con %ld: T1 khóa M1 rồi M2, T2 khóa M2 rồi M1\n", ts_process_id());
    fflush(stdout);
    child_thread_t a = { &m1, &m2, "T1", "M1", "M2", hold_ms, &barrier };
    child_thread_t b = { &m2, &m1, "T2", "M2", "M1", hold_ms, &barrier };
    pthread_t ta, tb;
    int rc = pthread_create(&ta, NULL, child_thread_main, &a);
    if (rc == 0) {
        rc = pthread_create(&tb, NULL, child_thread_main, &b);
        if (rc != 0)
            ts_barrier_break(&barrier);
        TS_PT_CHECK(pthread_join(ta, NULL));
        if (rc == 0)
            TS_PT_CHECK(pthread_join(tb, NULL));
    }
    ts_barrier_destroy(&barrier);
    pthread_mutex_destroy(&m2);
    pthread_mutex_destroy(&m1);
    if (rc != 0)
        return 3;
    printf("Tiến trình con kết thúc, chưa xảy ra bế tắc\n");
    fflush(stdout);
    return 0;
}

/* ===================== driver ===================== */

int dl_run(const dl_config_t *cfg, dl_result_t *res)
{
    char err[128];
    memset(res, 0, sizeof *res);
    if (dl_validate(cfg, err, sizeof err) != 0) {
        LOG_ERROR(MOD, "%s", err);
        return EINVAL;
    }
    res->strategy = cfg->strategy;
    res->threads = cfg->threads;
    uint64_t t0 = ts_now_ns();

    if (cfg->strategy == DL_PROCESS) {
#if TS_HAVE_FORK
        monitor_set_status("Giám sát bế tắc thật trong tiến trình con riêng");
        int rc = run_process_strategy(cfg, res);
        res->elapsed_ns = ts_now_ns() - t0;
        res->cancelled = ts_cancel_requested();
        return rc;
#else
        res->process_supported = false;
        LOG_WARN(MOD, "Máy này thiếu fork(), bỏ qua chế độ tiến trình");
        res->elapsed_ns = ts_now_ns() - t0;
        return 0;
#endif
    }

    dl_shared_t *s = calloc(1, sizeof *s);
    dl_thread_t *threads = calloc((size_t)cfg->threads, sizeof *threads);
    pthread_t *tids = calloc((size_t)cfg->threads, sizeof *tids);
    if (s == NULL || threads == NULL || tids == NULL) {
        free(s);
        free(threads);
        free(tids);
        return ENOMEM;
    }
    s->cfg = *cfg;
    s->n = cfg->threads;
    TS_PT_CHECK(pthread_mutex_init(&s->reg_lock, NULL));
    for (int i = 0; i < s->n; i++) {
        TS_PT_CHECK(pthread_mutex_init(&s->res[i], NULL));
        s->holder[i] = -1;
        s->waiting_for[i] = -1;
        atomic_init(&s->abort_req[i], false);
    }
    atomic_init(&s->stop_watchdog, false);
    atomic_init(&s->stop_all, false);
    atomic_init(&s->rounds_done, 0);
    atomic_init(&s->retries, 0);
    atomic_init(&s->timeouts, 0);
    atomic_init(&s->aborts, 0);
    TS_PT_CHECK(ts_barrier_init(&s->barrier, s->n));
    s->start_ns = t0;

    res->rounds_expected = (long)cfg->threads * cfg->rounds;
    monitor_set_progress(0, (uint64_t)res->rounds_expected);
    monitor_set_status("Chiến lược %s: %d luồng, %d tài nguyên (Ti cần Ri và Ri+1)",
                       dl_strategy_name(cfg->strategy), s->n, s->n);
    LOG_INFO(MOD, "Chiến lược %s, %d luồng x %d vòng", dl_strategy_name(cfg->strategy), s->n,
             cfg->rounds);
    for (int i = 0; i < s->n; i++)
        s->monitor_ids[i] = monitor_register("Tài nguyên", "T%d", i + 1);
    s->watchdog_monitor_id = monitor_register("Giám sát", "Luồng giám sát");
    publish_view(s);

    pthread_t wd;
    int start_error = pthread_create(&wd, NULL, watchdog_main, s);
    bool wd_started = start_error == 0;
    if (!wd_started)
        LOG_ERROR(MOD, "Không thể tạo luồng giám sát");

    int created = 0;
    for (int i = 0; wd_started && i < s->n; i++) {
        threads[i].s = s;
        threads[i].index = i;
        threads[i].rng = 0x5EED0000ULL + (uint64_t)i * 7919U;
        start_error = pthread_create(&tids[i], NULL, philosopher_main, &threads[i]);
        if (start_error != 0) {
            LOG_ERROR(MOD, "Không tạo được T%d, đang dừng mô phỏng", i + 1);
            atomic_store(&s->stop_all, true);
            ts_barrier_break(&s->barrier);
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++)
        TS_PT_CHECK(pthread_join(tids[i], NULL));
    atomic_store(&s->stop_watchdog, true);
    if (wd_started)
        TS_PT_CHECK(pthread_join(wd, NULL));
    res->elapsed_ns = ts_now_ns() - t0;

    res->detections = s->detections;
    res->deadlock_formed = s->detections > 0;
    res->cycle_len = s->cycle_len;
    memcpy(res->cycle, s->cycle, sizeof res->cycle);
    ts_strlcpy(res->cycle_text, s->cycle_text, sizeof res->cycle_text);
    res->victims = s->victims;
    res->first_detect_ns = s->first_detect_ns;
    res->rounds_completed = atomic_load(&s->rounds_done);
    res->retries = atomic_load(&s->retries);
    res->timeouts = atomic_load(&s->timeouts);
    res->aborts = atomic_load(&s->aborts);
    res->completed_all = res->rounds_completed == res->rounds_expected;
    res->cancelled = ts_cancel_requested() || atomic_load(&s->stop_all);

    ts_barrier_destroy(&s->barrier);
    for (int i = 0; i < s->n; i++)
        TS_PT_CHECK(pthread_mutex_destroy(&s->res[i]));
    TS_PT_CHECK(pthread_mutex_destroy(&s->reg_lock));
    LOG_INFO(MOD, "Hoàn tất %ld/%ld vòng, phát hiện %d lần bế tắc, %ld lần thử lại, %ld lần hết hạn",
             res->rounds_completed, res->rounds_expected, res->detections, res->retries,
             res->timeouts);
    monitor_set_status("Hoàn tất");
    free(s);
    free(threads);
    free(tids);
    return start_error;
}

void dl_report(const dl_config_t *cfg, const dl_result_t *res, ts_report_t *rep)
{
    char buf[48];
    report_header(rep, "Cấu hình");
    report_kv(rep, "Chiến lược", "%s", dl_strategy_name(cfg->strategy));
    ts_format_duration(res->elapsed_ns, buf, sizeof buf);
    if (cfg->strategy == DL_PROCESS) {
        report_kv(rep, "Thời hạn giám sát", "%d ms", cfg->watchdog_ms);
        if (!res->process_supported) {
            report_line(rep, RPT_WARN, "Máy này thiếu fork()/exec(). Chế độ tiến trình chạy trên NetBSD/POSIX.");
            return;
        }
        report_header(rep, "Tiến trình con riêng");
        report_kv(rep, "PID tiến trình con", "%ld", res->child_pid);
        for (int i = 0; i < res->child_lines && i < (int)TS_ARRAY_LEN(res->child_log); i++)
            report_kv(rep, i == 0 ? "Đầu ra tiến trình con" : "", "%s", res->child_log[i]);
        report_kv(rep, "Mã thoát tiến trình con", "%d%s", res->child_exit_code,
                  res->child_killed ? " (128+SIGKILL)" : "");
        report_kv(rep, "Tổng thời gian của tiến trình cha", "%s", buf);
        report_header(rep, "Tự kiểm tra");
        report_check(rep, res->deadlock_formed, "Luồng giám sát phát hiện bế tắc do pthread_mutex_lock và tiến trình con đã bị dừng");
        report_check(rep, true, "Chương trình chính hoàn tất sau %s", buf);
        if (res->child_exit_code == 127)
            report_line(rep, RPT_WARN, "exec thất bại, hãy chạy threadsync từ thư mục chứa chương trình");
        report_line(rep, RPT_NOTE, "Luồng ngoài không thể nhả mutex thay cho chủ sở hữu. Cô lập ví dụ trong tiến trình con cho phép hệ điều hành thu hồi tài nguyên.");
        return;
    }
    report_kv(rep, "Số luồng / tài nguyên", "%d / %d (Ti cần Ri và R(i+1) mod n)", cfg->threads,
              cfg->threads);
    report_kv(rep, "Số vòng mỗi luồng", "%d", cfg->rounds);
    report_kv(rep, "Thời gian giữ khóa", "%d ms", cfg->hold_ms);
    if (res->cancelled)
        report_line(rep, RPT_WARN, "Đã hủy hoặc không tạo được luồng");

    report_header(rep, "Kết quả");
    report_kv(rep, "Số vòng hoàn tất", "%ld / %ld", res->rounds_completed, res->rounds_expected);
    report_kv(rep, "Số chu trình trong đồ thị chờ", "%d", res->detections);
    if (res->detections > 0) {
        report_kv(rep, "Chu trình cuối", "%s", res->cycle_text);
        report_kv(rep, "Thời gian đến lần phát hiện đầu", "%.1f ms", ts_ns_to_ms(res->first_detect_ns));
    }
    report_kv(rep, "Số lần chọn luồng phục hồi / hủy", "%d / %ld", res->victims, res->aborts);
    report_kv(rep, "Số lần thử lại với trylock", "%ld", res->retries);
    report_kv(rep, "Số lần timedlock hết hạn", "%ld", res->timeouts);
    report_kv(rep, "Tổng thời gian", "%s", buf);

    report_header(rep, "Tự kiểm tra");
    report_check(rep, true, "Đã thu hồi tất cả các luồng (%s)", buf);
    switch (cfg->strategy) {
    case DL_DETECT:
        report_check(rep, res->detections >= 1, "Phát hiện bế tắc qua đồ thị chờ");
        if (!res->cancelled)
            report_check(rep, res->completed_all, "Hoàn tất mọi vòng sau khi luồng được chọn nhả khóa");
        report_line(rep, RPT_NOTE, "Luồng được chọn chủ động nhả khóa của mình để hệ thống tiếp tục.");
        break;
    case DL_ORDERING:
        report_check(rep, res->detections == 0, "Không xuất hiện vòng chờ");
        if (!res->cancelled)
            report_check(rep, res->completed_all, "Đã hoàn tất mọi vòng");
        report_line(rep, RPT_NOTE, "Các luồng lấy khóa theo thứ tự chỉ số tăng dần để phá điều kiện chờ vòng.");
        break;
    case DL_TRYLOCK:
        report_check(rep, res->detections == 0, "trylock trả về ngay nên không tạo chu trình chờ");
        if (!res->cancelled)
            report_check(rep, res->completed_all, "Hoàn tất mọi vòng (%ld lần thử lại)",
                         res->retries);
        report_line(rep, RPT_NOTE, "Khi trylock thất bại, luồng nhả khóa đang giữ và chờ ngẫu nhiên trước khi thử lại để giảm nguy cơ các luồng liên tục cản nhau.");
        break;
    case DL_TIMEOUT:
        if (!res->cancelled)
            report_check(rep, res->completed_all, "Hoàn tất mọi vòng (%ld lần hết hạn)",
                         res->timeouts);
        report_line(rep, RPT_NOTE, "timedlock giới hạn thời gian chờ. Hết thời hạn đã phá %d chu trình tạm thời.",
                    res->detections);
        break;
    default:
        break;
    }
    report_header(rep, "Điều kiện Coffman");
    report_line(rep, RPT_NOTE, "1. Loại trừ lẫn nhau: mỗi mutex chỉ có một chủ sở hữu tại một thời điểm.");
    report_line(rep, RPT_NOTE, "2. Giữ và chờ: luồng giữ R(i) trong khi yêu cầu R(i+1).");
    report_line(rep, RPT_NOTE, "3. Không thu hồi cưỡng bức: chỉ chủ sở hữu được nhả mutex.");
    report_line(rep, RPT_NOTE, "4. Chờ vòng: T1 chờ T2, đến Tn lại chờ T1. Phá một trong bốn điều kiện sẽ ngăn bế tắc.");
}
