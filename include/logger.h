/*
 * logger.h - Thread-safe logger.
 *
 * Every entry carries: timestamp, level, logical thread name, module and
 * message. Entries go to three independent sinks, each with its own level:
 *   - an in-memory ring buffer (read by the TUI Event Log through snapshots),
 *   - the log file logs/threadsync.log,
 *   - the console (CLI mode only; disabled while curses owns the terminal).
 *
 * Locking: the logger mutex is a LEAF lock. While holding it the logger never
 * calls any other module, so logging from inside any critical section can
 * never create a lock-order cycle (no deadlock with application mutexes).
 */
#ifndef TS_LOGGER_H
#define TS_LOGGER_H

#include "common.h"

typedef enum {
    TS_LOG_DEBUG = 0,
    TS_LOG_INFO  = 1,
    TS_LOG_WARN  = 2,
    TS_LOG_ERROR = 3,
    TS_LOG_OFF   = 4
} ts_log_level_t;

typedef enum {
    TS_LOG_SINK_MEMORY = 0,
    TS_LOG_SINK_FILE,
    TS_LOG_SINK_CONSOLE,
    TS_LOG_SINK_COUNT
} ts_log_sink_t;

typedef struct {
    uint64_t       seq;
    char           time_text[16];        /* HH:MM:SS.mmm wall clock      */
    ts_log_level_t level;
    char           thread[TS_NAME_LEN];  /* logical thread name           */
    char           module[16];
    char           message[TS_LOG_MSG_LEN];
} ts_log_entry_t;

int  logger_init(const char *file_path);   /* NULL: memory/console only */
void logger_shutdown(void);
void logger_flush(void);

void           logger_set_level(ts_log_sink_t sink, ts_log_level_t level);
ts_log_level_t logger_get_level(ts_log_sink_t sink);

/* Logical thread name stored in thread-local storage (C11 _Thread_local). */
void        logger_set_thread_name(const char *fmt, ...) TS_PRINTF_LIKE(1, 2);
const char *logger_thread_name(void);

void ts_log(ts_log_level_t level, const char *module, const char *fmt, ...)
    TS_PRINTF_LIKE(3, 4);

/* Copies the newest entries (oldest first) with level >= min_level. */
size_t   logger_snapshot(ts_log_entry_t *out, size_t max, ts_log_level_t min_level);
uint64_t logger_last_seq(void);
uint64_t logger_total_count(ts_log_level_t level);

const char *logger_level_name(ts_log_level_t level);
const char *logger_file_path(void);
bool        logger_parse_level(const char *text, ts_log_level_t *out);

#define LOG_DEBUG(module, ...) ts_log(TS_LOG_DEBUG, module, __VA_ARGS__)
#define LOG_INFO(module, ...)  ts_log(TS_LOG_INFO, module, __VA_ARGS__)
#define LOG_WARN(module, ...)  ts_log(TS_LOG_WARN, module, __VA_ARGS__)
#define LOG_ERROR(module, ...) ts_log(TS_LOG_ERROR, module, __VA_ARGS__)

#endif /* TS_LOGGER_H */
