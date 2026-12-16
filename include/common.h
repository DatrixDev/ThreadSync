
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


_Noreturn void ts_fatal(const char *file, int line, const char *fmt, ...)
    TS_PRINTF_LIKE(3, 4);
#define TS_FATAL(...) ts_fatal(__FILE__, __LINE__, __VA_ARGS__)


#define TS_PT_CHECK(call)                                                   \
    do {                                                                    \
        int ts_pt_rc_ = (call);                                             \
        if (ts_pt_rc_ != 0)                                                 \
            ts_fatal(__FILE__, __LINE__, "%s failed (error %d: %s)", #call, \
                     ts_pt_rc_, strerror(ts_pt_rc_));                       \
    } while (0)


size_t ts_strlcpy(char *dst, const char *src, size_t size);
int    ts_parse_long(const char *text, long min, long max, long *out);
int    ts_parse_u64(const char *text, uint64_t min, uint64_t max, uint64_t *out);
char  *ts_trim(char *text);
void   ts_format_duration(uint64_t ns, char *buf, size_t len);
void   ts_format_count(uint64_t value, char *buf, size_t len);
int    ts_split_args(char *line, char **argv, int max_args);
bool   ts_str_ieq(const char *a, const char *b);

#endif 
