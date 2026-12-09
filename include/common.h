/*
 * common.h - Common includes, helper macros and small utility functions.
 *
 * Naming convention used in the whole project:
 *   - public functions are prefixed by their module (logger_, monitor_,
 *     pool_, tq_, taskmgr_, ...), generic helpers use the ts_ prefix;
 *   - types end with _t, constants and macros are UPPER_CASE.
 */
#ifndef TS_COMMON_H
#define TS_COMMON_H

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config.h"

#if defined(__MINGW32__)
/* Development host only: check against C99 printf (UCRT), not the MS one. */
#define TS_PRINTF_LIKE(fmt_index, first_arg) \
    __attribute__((format(gnu_printf, fmt_index, first_arg)))
#elif defined(__GNUC__) || defined(__clang__)
#define TS_PRINTF_LIKE(fmt_index, first_arg) \
    __attribute__((format(printf, fmt_index, first_arg)))
#else
#define TS_PRINTF_LIKE(fmt_index, first_arg)
#endif

#define TS_UNUSED(x)      ((void)(x))
#define TS_ARRAY_LEN(a)   (sizeof(a) / sizeof((a)[0]))
#define TS_MIN(a, b)      ((a) < (b) ? (a) : (b))
#define TS_MAX(a, b)      ((a) > (b) ? (a) : (b))

/*
 * ts_fatal() reports an unrecoverable programming error (for example a
 * pthread_mutex_unlock() that fails) and aborts. It is NOT used for normal
 * runtime errors such as invalid input or resource exhaustion: those are
 * returned to the caller as error codes.
 */
_Noreturn void ts_fatal(const char *file, int line, const char *fmt, ...)
    TS_PRINTF_LIKE(3, 4);
#define TS_FATAL(...) ts_fatal(__FILE__, __LINE__, __VA_ARGS__)

/*
 * pthread_* functions return 0 or an error number (they do not set errno).
 * TS_PT_CHECK is used for calls that can only fail because of a bug
 * (lock/unlock/signal on a valid object).
 */
#define TS_PT_CHECK(call)                                                   \
    do {                                                                    \
        int ts_pt_rc_ = (call);                                             \
        if (ts_pt_rc_ != 0)                                                 \
            ts_fatal(__FILE__, __LINE__, "%s failed (error %d: %s)", #call, \
                     ts_pt_rc_, strerror(ts_pt_rc_));                       \
    } while (0)

/* ---- string / number helpers (src/utils/strutil.c) ---- */
size_t ts_strlcpy(char *dst, const char *src, size_t size);
int    ts_parse_long(const char *text, long min, long max, long *out);
int    ts_parse_u64(const char *text, uint64_t min, uint64_t max, uint64_t *out);
char  *ts_trim(char *text);
void   ts_format_duration(uint64_t ns, char *buf, size_t len);
void   ts_format_count(uint64_t value, char *buf, size_t len);
int    ts_split_args(char *line, char **argv, int max_args);
bool   ts_str_ieq(const char *a, const char *b);

#endif /* TS_COMMON_H */
