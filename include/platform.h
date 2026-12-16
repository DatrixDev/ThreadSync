
#ifndef TS_PLATFORM_H
#define TS_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#if defined(_WIN32) && !defined(TS_FORCE_POSIX_CHECK)
#define TS_HOST_IS_WINDOWS 1
#define TS_HAVE_FORK       0   
#else
#define TS_HOST_IS_WINDOWS 0
#define TS_HAVE_FORK       1
#endif

#define TS_NS_PER_US  1000ULL
#define TS_NS_PER_MS  1000000ULL
#define TS_NS_PER_SEC 1000000000ULL


uint64_t ts_now_ns(void);


void ts_sleep_ns(uint64_t ns);
void ts_sleep_us(uint64_t us);
void ts_sleep_ms(uint64_t ms);


void ts_deadline_after(clockid_t clock_id, uint64_t ns_from_now, struct timespec *out);

double ts_ns_to_ms(uint64_t ns);
double ts_ns_to_us(uint64_t ns);

int  ts_cpu_count(void);
int  ts_ensure_dir(const char *path);
void ts_os_description(char *buf, size_t len);
const char *ts_strerror(int err, char *buf, size_t len);
bool ts_stdout_is_tty(void);
bool ts_stdin_is_tty(void);
long ts_process_id(void);
void ts_wall_time_text(char *buf, size_t len, bool with_date);
void ts_timestamp_for_file(char *buf, size_t len);

#endif 
