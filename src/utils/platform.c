/*
 * platform.c - POSIX portability helpers (time, sleep, CPU count, files).
 *
 * The #if TS_HOST_IS_WINDOWS branches exist only so that the project can be
 * compiled and unit-tested on the Windows development machine (MinGW-w64 +
 * winpthreads). On NetBSD only the POSIX branches are compiled.
 */
#include "platform.h"

#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if TS_HOST_IS_WINDOWS
#include <direct.h>
#include <io.h>
#else
#include <sys/utsname.h>
#endif

uint64_t ts_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        TS_FATAL("clock_gettime(CLOCK_MONOTONIC) thất bại: errno %d", errno);
    return (uint64_t)ts.tv_sec * TS_NS_PER_SEC + (uint64_t)ts.tv_nsec;
}

void ts_sleep_ns(uint64_t ns)
{
    struct timespec req;
    struct timespec rem;
    req.tv_sec = (time_t)(ns / TS_NS_PER_SEC);
    req.tv_nsec = (long)(ns % TS_NS_PER_SEC);
    /* nanosleep() returns early with EINTR when a signal arrives: continue
     * with the remaining time so the requested duration is respected. */
    while (nanosleep(&req, &rem) != 0) {
        if (errno != EINTR)
            break;
        req = rem;
    }
}

void ts_sleep_us(uint64_t us) { ts_sleep_ns(us * TS_NS_PER_US); }
void ts_sleep_ms(uint64_t ms) { ts_sleep_ns(ms * TS_NS_PER_MS); }

void ts_deadline_after(clockid_t clock_id, uint64_t ns_from_now, struct timespec *out)
{
    struct timespec now;
    if (clock_gettime(clock_id, &now) != 0)
        TS_FATAL("clock_gettime thất bại: errno %d", errno);
    uint64_t nsec = (uint64_t)now.tv_nsec + (ns_from_now % TS_NS_PER_SEC);
    out->tv_sec = now.tv_sec + (time_t)(ns_from_now / TS_NS_PER_SEC) +
                  (time_t)(nsec / TS_NS_PER_SEC);
    out->tv_nsec = (long)(nsec % TS_NS_PER_SEC);
}

double ts_ns_to_ms(uint64_t ns) { return (double)ns / 1e6; }
double ts_ns_to_us(uint64_t ns) { return (double)ns / 1e3; }

int ts_cpu_count(void)
{
#if TS_HOST_IS_WINDOWS
    const char *env = getenv("NUMBER_OF_PROCESSORS");
    long n = 0;
    if (env != NULL && ts_parse_long(env, 1, 4096, &n) == 0)
        return (int)n;
    return 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

/* Creates a directory (one level) if it does not exist yet. */
int ts_ensure_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
#if TS_HOST_IS_WINDOWS
    if (_mkdir(path) != 0 && errno != EEXIST)
        return errno;
#else
    if (mkdir(path, 0755) != 0 && errno != EEXIST)
        return errno;
#endif
    return 0;
}

void ts_os_description(char *buf, size_t len)
{
#if TS_HOST_IS_WINDOWS
    snprintf(buf, len, "Windows (máy phát triển, MinGW-w64/winpthreads)");
#else
    struct utsname u;
    if (uname(&u) == 0)
        snprintf(buf, len, "%s %s %s", u.sysname, u.release, u.machine);
    else
        snprintf(buf, len, "không xác định (uname thất bại)");
#endif
}

const char *ts_strerror(int err, char *buf, size_t len)
{
#if TS_HOST_IS_WINDOWS
    if (strerror_s(buf, len, err) != 0)
        snprintf(buf, len, "lỗi %d", err);
#else
    /* XSI-compliant strerror_r (int return) with _POSIX_C_SOURCE=200809L. */
    if (strerror_r(err, buf, len) != 0)
        snprintf(buf, len, "lỗi %d", err);
#endif
    return buf;
}

bool ts_stdout_is_tty(void) { return isatty(STDOUT_FILENO) != 0; }
bool ts_stdin_is_tty(void) { return isatty(STDIN_FILENO) != 0; }
long ts_process_id(void) { return (long)getpid(); }

void ts_wall_time_text(char *buf, size_t len, bool with_date)
{
    struct timespec ts;
    struct tm tmv;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts_strlcpy(buf, "??:??:??", len);
        return;
    }
    time_t secs = ts.tv_sec;
    if (localtime_r(&secs, &tmv) == NULL) {
        ts_strlcpy(buf, "??:??:??", len);
        return;
    }
    int ms = (int)(ts.tv_nsec / 1000000L);
    if (with_date)
        snprintf(buf, len, "%04d-%02d-%02d %02d:%02d:%02d.%03d", tmv.tm_year + 1900,
                 tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ms);
    else
        snprintf(buf, len, "%02d:%02d:%02d.%03d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ms);
}

void ts_timestamp_for_file(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_r(&now, &tmv) == NULL) {
        ts_strlcpy(buf, "không xác định", len);
        return;
    }
    snprintf(buf, len, "%04d%02d%02d_%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1,
             tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}
