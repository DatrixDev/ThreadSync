/*
 * sysinfo.c - Menu 13: System Information.
 *
 * Besides static facts (OS, CPUs, compiler, feature macros) this module runs
 * small LIVE checks of every POSIX facility the project depends on, so a
 * missing or misbehaving feature on a given NetBSD installation is visible
 * immediately instead of showing up as a strange demo result.
 */
#include "sysinfo.h"

#include "logger.h"
#include "platform.h"
#include "semaphore_demo.h"
#include "sync_utils.h"
#include "tui.h"

#if defined(__NetBSD__)
#include <sys/param.h>
#endif

#include <time.h>
#include <unistd.h>

#define MOD "SysInfo"

#define STR_(x) #x
#define STR(x)  STR_(x)

static void feature(ts_report_t *rep, const char *name, const char *value)
{
    report_kv(rep, name, "%s", value);
}

/* ---- live checks ---- */

static bool check_monotonic(char *msg, size_t len)
{
    struct timespec res, a, b;
    if (clock_gettime(CLOCK_MONOTONIC, &a) != 0) {
        snprintf(msg, len, "clock_gettime(CLOCK_MONOTONIC) failed (errno %d)", errno);
        return false;
    }
    bool monotonic = true;
    for (int i = 0; i < 2000; i++) {
        clock_gettime(CLOCK_MONOTONIC, &b);
        if (b.tv_sec < a.tv_sec || (b.tv_sec == a.tv_sec && b.tv_nsec < a.tv_nsec))
            monotonic = false;
        a = b;
    }
    long res_ns = clock_getres(CLOCK_MONOTONIC, &res) == 0 ? (long)res.tv_nsec : -1;
    snprintf(msg, len, "CLOCK_MONOTONIC works, never went backwards in 2000 reads, "
                       "resolution %ld ns", res_ns);
    return monotonic;
}

static bool check_cond_timedwait(char *msg, size_t len)
{
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv;
    clockid_t clk;
    if (ts_cond_init_clock(&cv, &clk) != 0) {
        snprintf(msg, len, "pthread_cond_init failed");
        return false;
    }
    uint64_t t0 = ts_now_ns();
    ts_lock(&m);
    int rc = ts_cond_timedwait_ns(&cv, &m, clk, 30 * TS_NS_PER_MS);
    ts_unlock(&m);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    pthread_cond_destroy(&cv);
    pthread_mutex_destroy(&m);
    snprintf(msg, len, "pthread_cond_timedwait(30 ms) -> %s after %.1f ms, clock %s",
             rc == ETIMEDOUT ? "ETIMEDOUT" : "other", ms,
             clk == CLOCK_MONOTONIC ? "MONOTONIC (condattr_setclock)" : "REALTIME (fallback)");
    return rc == ETIMEDOUT && ms >= 25.0;
}

static bool check_rwlock(char *msg, size_t len)
{
    pthread_rwlock_t rw;
    if (pthread_rwlock_init(&rw, NULL) != 0) {
        snprintf(msg, len, "pthread_rwlock_init failed");
        return false;
    }
    int r1 = pthread_rwlock_rdlock(&rw);
    int r2 = pthread_rwlock_tryrdlock(&rw); /* a second reader is allowed */
    int w = pthread_rwlock_trywrlock(&rw);  /* a writer must be refused   */
    if (r2 == 0)
        pthread_rwlock_unlock(&rw);
    if (r1 == 0)
        pthread_rwlock_unlock(&rw);
    int w2 = pthread_rwlock_trywrlock(&rw); /* now free: writer succeeds  */
    if (w2 == 0)
        pthread_rwlock_unlock(&rw);
    pthread_rwlock_destroy(&rw);
    snprintf(msg, len, "rwlock: 2 readers together %s, writer refused while read-locked (%s), "
                       "writer ok when free %s",
             r2 == 0 ? "ok" : "FAILED", w == EBUSY ? "EBUSY" : "unexpected",
             w2 == 0 ? "ok" : "FAILED");
    return r1 == 0 && r2 == 0 && w == EBUSY && w2 == 0;
}

static void *timedlock_probe(void *p)
{
    pthread_mutex_t *m = p;
    struct timespec dl;
    ts_deadline_after(CLOCK_REALTIME, 30 * TS_NS_PER_MS, &dl); /* timedlock uses REALTIME */
    int rc = pthread_mutex_timedlock(m, &dl);
    if (rc == 0)
        pthread_mutex_unlock(m);
    return (void *)(intptr_t)rc;
}

static bool check_timedlock(char *msg, size_t len)
{
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_t t;
    void *ret = NULL;
    ts_lock(&m);
    uint64_t t0 = ts_now_ns();
    int rc = pthread_create(&t, NULL, timedlock_probe, &m);
    if (rc == 0)
        TS_PT_CHECK(pthread_join(t, &ret));
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    ts_unlock(&m); /* unlocked by its owner, the main thread */
    pthread_mutex_destroy(&m);
    int r = (int)(intptr_t)ret;
    snprintf(msg, len, "pthread_mutex_timedlock on a held mutex -> %s after %.1f ms",
             r == ETIMEDOUT ? "ETIMEDOUT" : "unexpected", ms);
    return rc == 0 && r == ETIMEDOUT;
}

static bool check_errorcheck(char *msg, size_t len)
{
    pthread_mutexattr_t a;
    pthread_mutex_t m;
    if (pthread_mutexattr_init(&a) != 0) {
        snprintf(msg, len, "mutex attributes unavailable");
        return false;
    }
    int type_rc = pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    if (type_rc != 0 || pthread_mutex_init(&m, &a) != 0) {
        pthread_mutexattr_destroy(&a);
        snprintf(msg, len, "ERRORCHECK mutex unavailable");
        return false;
    }
    pthread_mutexattr_destroy(&a);
    ts_lock(&m);
    int relock = pthread_mutex_lock(&m); /* same owner again: EDEADLK, no hang */
    ts_unlock(&m);
    pthread_mutex_destroy(&m);
    snprintf(msg, len, "ERRORCHECK mutex relocked by its owner -> %s (instead of hanging)",
             relock == EDEADLK ? "EDEADLK" : "unexpected");
    return type_rc == 0 && relock == EDEADLK;
}

static void *nop_thread(void *p)
{
    return p;
}

static bool check_thread_cost(char *msg, size_t len)
{
    enum { N = 32 };
    uint64_t t0 = ts_now_ns();
    int ok = 0;
    for (int i = 0; i < N; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, nop_thread, NULL) == 0) {
            TS_PT_CHECK(pthread_join(t, NULL));
            ok++;
        }
    }
    double us = ts_ns_to_us(ts_now_ns() - t0) / (ok ? ok : 1);
    snprintf(msg, len, "%d/%d threads created and joined, average %.1f us per create+join", ok,
             N, us);
    return ok == N;
}

void sysinfo_report(ts_report_t *rep)
{
    char buf[160];

    report_header(rep, "Application");
    feature(rep, "Version", TS_APP_VERSION);
    feature(rep, "Built", __DATE__ " " __TIME__);
#if defined(__VERSION__)
    feature(rep, "Compiler", __VERSION__);
#endif
    report_kv(rep, "C standard (__STDC_VERSION__)", "%ld", (long)__STDC_VERSION__);
#if defined(TS_DEBUG_BUILD)
    feature(rep, "Build type", "debug (-O0 -g)");
#else
    feature(rep, "Build type", "release");
#endif
    feature(rep, "Curses TUI", tui_compiled_in() ? "compiled in" : "not compiled (TS_NO_CURSES)");
    feature(rep, "fork()/exec process demos", TS_HAVE_FORK ? "available" : "not on this host");

    report_header(rep, "Operating system");
    ts_os_description(buf, sizeof buf);
    feature(rep, "System (uname)", buf);
    report_kv(rep, "Online CPUs (sysconf)", "%d", ts_cpu_count());
    report_kv(rep, "Process id", "%ld", ts_process_id());
#if TS_HOST_IS_WINDOWS
    report_line(rep, RPT_WARN, "Development host (Windows/MinGW): the target system is NetBSD.");
#endif
#if defined(__NetBSD_Version__)
    report_kv(rep, "__NetBSD_Version__", "%ld", (long)__NetBSD_Version__);
#endif
    pthread_attr_t attr;
    size_t stack = 0;
    if (pthread_attr_init(&attr) == 0) {
        pthread_attr_getstacksize(&attr, &stack);
        pthread_attr_destroy(&attr);
    }
    report_kv(rep, "Default thread stack size", "%zu KB", stack / 1024);

    report_header(rep, "POSIX feature macros (<unistd.h>)");
#if defined(_POSIX_VERSION)
    report_kv(rep, "_POSIX_VERSION", "%ld", (long)_POSIX_VERSION);
#else
    feature(rep, "_POSIX_VERSION", "not defined");
#endif
#if defined(_POSIX_THREADS)
    feature(rep, "_POSIX_THREADS", STR(_POSIX_THREADS));
#else
    feature(rep, "_POSIX_THREADS", "not defined");
#endif
#if defined(_POSIX_SEMAPHORES)
    feature(rep, "_POSIX_SEMAPHORES", STR(_POSIX_SEMAPHORES));
#else
    feature(rep, "_POSIX_SEMAPHORES", "not defined");
#endif
#if defined(_POSIX_TIMEOUTS)
    feature(rep, "_POSIX_TIMEOUTS", STR(_POSIX_TIMEOUTS));
#else
    feature(rep, "_POSIX_TIMEOUTS", "not defined");
#endif
#if defined(_POSIX_READER_WRITER_LOCKS)
    feature(rep, "_POSIX_READER_WRITER_LOCKS", STR(_POSIX_READER_WRITER_LOCKS));
#else
    feature(rep, "_POSIX_READER_WRITER_LOCKS", "not defined");
#endif
#if defined(_POSIX_MONOTONIC_CLOCK)
    feature(rep, "_POSIX_MONOTONIC_CLOCK", STR(_POSIX_MONOTONIC_CLOCK));
#else
    feature(rep, "_POSIX_MONOTONIC_CLOCK", "not defined");
#endif
#if defined(_POSIX_CLOCK_SELECTION)
    feature(rep, "_POSIX_CLOCK_SELECTION", STR(_POSIX_CLOCK_SELECTION));
#else
    feature(rep, "_POSIX_CLOCK_SELECTION", "not defined");
#endif
    report_line(rep, RPT_NOTE, "A macro that is 'not defined' does not prove the feature is "
                               "missing: the live checks below are what counts.");

    report_header(rep, "Live checks of the facilities used by ThreadSync");
    struct {
        bool (*fn)(char *, size_t);
    } checks[] = { { check_monotonic }, { check_cond_timedwait }, { check_rwlock },
                   { check_timedlock }, { check_errorcheck }, { check_thread_cost } };
    for (size_t i = 0; i < TS_ARRAY_LEN(checks); i++) {
        bool ok = checks[i].fn(buf, sizeof buf);
        report_check(rep, ok, "%s", buf);
    }
    bool sem_ok = semdemo_self_test(buf, sizeof buf) == 0;
    report_check(rep, sem_ok, "unnamed semaphore: %s", buf);
    const char *lp = logger_file_path();
    report_check(rep, lp != NULL, "log file: %s", lp ? lp : "not open (memory only)");
    LOG_INFO(MOD, "system information collected (%d checks passed, %d failed)",
             rep->checks_passed, rep->checks_failed);
}
