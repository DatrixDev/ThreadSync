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
        snprintf(msg, len, "clock_gettime(CLOCK_MONOTONIC) thất bại (errno %d)", errno);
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
    snprintf(msg, len, "CLOCK_MONOTONIC không lùi qua 2000 lần đọc, độ phân giải %ld ns", res_ns);
    return monotonic;
}

static bool check_cond_timedwait(char *msg, size_t len)
{
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv;
    clockid_t clk;
    if (ts_cond_init_clock(&cv, &clk) != 0) {
        snprintf(msg, len, "pthread_cond_init thất bại");
        return false;
    }
    ts_lock(&m);
    uint64_t t0 = ts_now_ns();
    struct timespec deadline;
    ts_deadline_after(clk, 30 * TS_NS_PER_MS, &deadline);
    /* Keep the first native observation visible even if the OS wakes early. */
    int first = pthread_cond_timedwait(&cv, &m, &deadline);
    double first_ms = ts_ns_to_ms(ts_now_ns() - t0);
    int rc = first;
    if (first == 0 || first == ETIMEDOUT) {
        /* Confirm expiry on the CV clock. Reuse the deadline after spurious wakeups. */
        struct timespec now;
        if (clock_gettime(clk, &now) != 0)
            rc = errno;
        else if (now.tv_sec < deadline.tv_sec ||
                 (now.tv_sec == deadline.tv_sec && now.tv_nsec < deadline.tv_nsec))
            rc = 0;
    }
    while (rc == 0)
        rc = ts_cond_wait_until(&cv, &m, clk, &deadline);
    ts_unlock(&m);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    pthread_cond_destroy(&cv);
    pthread_mutex_destroy(&m);
    snprintf(msg, len, "Chờ 30 ms (%s): pthread trả %d sau %.1f ms; kết thúc %s sau %.1f ms",
             clk == CLOCK_MONOTONIC ? "MONOTONIC" : "REALTIME", first, first_ms,
             rc == ETIMEDOUT ? "ETIMEDOUT" : "khác", ms);
    return rc == ETIMEDOUT && ms >= 30.0;
}

static bool check_rwlock(char *msg, size_t len)
{
    pthread_rwlock_t rw;
    if (pthread_rwlock_init(&rw, NULL) != 0) {
        snprintf(msg, len, "pthread_rwlock_init thất bại");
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
    snprintf(msg, len, "Khóa đọc/ghi: hai luồng cùng đọc %s, chặn ghi khi đang đọc (%s), ghi khi khóa rảnh %s",
             r2 == 0 ? "ok" : "THẤT BẠI", w == EBUSY ? "EBUSY" : "ngoài dự kiến",
             w2 == 0 ? "ok" : "THẤT BẠI");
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
    snprintf(msg, len, "pthread_mutex_timedlock trên khóa đang giữ trả %s sau %.1f ms",
             r == ETIMEDOUT ? "ETIMEDOUT" : "ngoài dự kiến", ms);
    return rc == 0 && r == ETIMEDOUT;
}

static bool check_errorcheck(char *msg, size_t len)
{
    pthread_mutexattr_t a;
    pthread_mutex_t m;
    if (pthread_mutexattr_init(&a) != 0) {
        snprintf(msg, len, "Không lấy được thuộc tính mutex");
        return false;
    }
    int type_rc = pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    if (type_rc != 0 || pthread_mutex_init(&m, &a) != 0) {
        pthread_mutexattr_destroy(&a);
        snprintf(msg, len, "Không hỗ trợ mutex ERRORCHECK");
        return false;
    }
    pthread_mutexattr_destroy(&a);
    ts_lock(&m);
    int relock = pthread_mutex_lock(&m); /* same owner again: EDEADLK, no hang */
    ts_unlock(&m);
    pthread_mutex_destroy(&m);
    snprintf(msg, len, "Chủ sở hữu khóa lại mutex ERRORCHECK, nhận %s",
             relock == EDEADLK ? "EDEADLK" : "ngoài dự kiến");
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
    snprintf(msg, len, "Đã tạo và thu hồi %d/%d luồng, trung bình %.1f µs mỗi lần tạo và thu hồi", ok,
             N, us);
    return ok == N;
}

void sysinfo_report(ts_report_t *rep)
{
    char buf[160];

    report_header(rep, "Ứng dụng");
    feature(rep, "Phiên bản", TS_APP_VERSION);
    feature(rep, "Thời điểm biên dịch", __DATE__ " " __TIME__);
#if defined(__VERSION__)
    feature(rep, "Trình biên dịch", __VERSION__);
#endif
    report_kv(rep, "Chuẩn C (__STDC_VERSION__)", "%ld", (long)__STDC_VERSION__);
#if defined(TS_DEBUG_BUILD)
    feature(rep, "Kiểu biên dịch", "Gỡ lỗi (-O0 -g)");
#else
    feature(rep, "Kiểu biên dịch", "Phát hành");
#endif
    feature(rep, "Giao diện curses", tui_compiled_in() ? "đã biên dịch" : "Đã tắt khi biên dịch (TS_NO_CURSES)");
    feature(rep, "Minh họa tiến trình bằng fork()/exec", TS_HAVE_FORK ? "có hỗ trợ" : "máy này chưa hỗ trợ");

    report_header(rep, "Hệ điều hành");
    ts_os_description(buf, sizeof buf);
    feature(rep, "Hệ thống (uname)", buf);
    report_kv(rep, "Số CPU hoạt động", "%d", ts_cpu_count());
    report_kv(rep, "Mã tiến trình", "%ld", ts_process_id());
#if TS_HOST_IS_WINDOWS
    report_line(rep, RPT_WARN, "Đang chạy trên Windows/MinGW. Hệ điều hành mục tiêu là NetBSD.");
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
    report_kv(rep, "Kích thước ngăn xếp mặc định", "%zu KB", stack / 1024);

    report_header(rep, "Các macro POSIX trong <unistd.h>");
#if defined(_POSIX_VERSION)
    report_kv(rep, "_POSIX_VERSION", "%ld", (long)_POSIX_VERSION);
#else
    feature(rep, "_POSIX_VERSION", "chưa định nghĩa");
#endif
#if defined(_POSIX_THREADS)
    feature(rep, "_POSIX_THREADS", STR(_POSIX_THREADS));
#else
    feature(rep, "_POSIX_THREADS", "chưa định nghĩa");
#endif
#if defined(_POSIX_SEMAPHORES)
    feature(rep, "_POSIX_SEMAPHORES", STR(_POSIX_SEMAPHORES));
#else
    feature(rep, "_POSIX_SEMAPHORES", "chưa định nghĩa");
#endif
#if defined(_POSIX_TIMEOUTS)
    feature(rep, "_POSIX_TIMEOUTS", STR(_POSIX_TIMEOUTS));
#else
    feature(rep, "_POSIX_TIMEOUTS", "chưa định nghĩa");
#endif
#if defined(_POSIX_READER_WRITER_LOCKS)
    feature(rep, "_POSIX_READER_WRITER_LOCKS", STR(_POSIX_READER_WRITER_LOCKS));
#else
    feature(rep, "_POSIX_READER_WRITER_LOCKS", "chưa định nghĩa");
#endif
#if defined(_POSIX_MONOTONIC_CLOCK)
    feature(rep, "_POSIX_MONOTONIC_CLOCK", STR(_POSIX_MONOTONIC_CLOCK));
#else
    feature(rep, "_POSIX_MONOTONIC_CLOCK", "chưa định nghĩa");
#endif
#if defined(_POSIX_CLOCK_SELECTION)
    feature(rep, "_POSIX_CLOCK_SELECTION", STR(_POSIX_CLOCK_SELECTION));
#else
    feature(rep, "_POSIX_CLOCK_SELECTION", "chưa định nghĩa");
#endif
    report_line(rep, RPT_NOTE, "Khi thiếu macro, hãy dùng các phép kiểm tra trực tiếp dưới đây để xác định khả năng hỗ trợ.");

    report_header(rep, "Kiểm tra các chức năng ThreadSync sử dụng");
    struct {
        bool (*fn)(char *, size_t);
    } checks[] = { { check_monotonic }, { check_cond_timedwait }, { check_rwlock },
                   { check_timedlock }, { check_errorcheck }, { check_thread_cost } };
    for (size_t i = 0; i < TS_ARRAY_LEN(checks); i++) {
        bool ok = checks[i].fn(buf, sizeof buf);
        report_check(rep, ok, "%s", buf);
    }
    bool sem_ok = semdemo_self_test(buf, sizeof buf) == 0;
    report_check(rep, sem_ok, "Semaphore vô danh: %s", buf);
    const char *lp = logger_file_path();
    report_check(rep, lp != NULL, "Tệp nhật ký: %s", lp ? lp : "chỉ ghi vào bộ nhớ");
    LOG_INFO(MOD, "Đã thu thập thông tin hệ thống (%d đạt, %d lỗi)",
             rep->checks_passed, rep->checks_failed);
}
