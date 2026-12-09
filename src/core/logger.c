/*
 * logger.c - Thread-safe logger with memory ring buffer, file and console.
 *
 * Why a mutex: several threads log concurrently; the ring buffer indices,
 * the sequence number and the FILE stream must be updated as one unit,
 * otherwise two threads could write the same ring slot or interleave lines.
 *
 * The message is formatted BEFORE taking the lock (vsnprintf can be slow), so
 * the critical section only copies a finished entry. The logger mutex is a
 * leaf lock: no other lock is ever acquired while it is held.
 */
#include "logger.h"

#include "platform.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/stat.h>

static struct {
    pthread_mutex_t lock;
    FILE           *file;
    char            path[256];
    ts_log_entry_t  ring[TS_LOG_RING_CAPACITY];
    size_t          next;         /* next ring slot to write */
    size_t          count;        /* valid entries in ring   */
    uint64_t        seq;
    unsigned        since_flush;
    uint64_t        level_counts[4];
} g_log = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* Levels are read on every ts_log() call without locking: atomics. */
static atomic_int g_levels[TS_LOG_SINK_COUNT] = { TS_LOG_INFO, TS_LOG_INFO, TS_LOG_INFO };

static _Thread_local char t_thread_name[TS_NAME_LEN];

static const char *const LEVEL_NAMES[] = { "DEBUG", "INFO", "WARN", "ERROR", "OFF" };

const char *logger_level_name(ts_log_level_t level)
{
    if ((int)level < 0 || level > TS_LOG_OFF)
        return "?";
    return LEVEL_NAMES[level];
}

bool logger_parse_level(const char *text, ts_log_level_t *out)
{
    for (int i = 0; i <= TS_LOG_OFF; i++) {
        if (ts_str_ieq(text, LEVEL_NAMES[i])) {
            *out = (ts_log_level_t)i;
            return true;
        }
    }
    if (ts_str_ieq(text, "warning")) {
        *out = TS_LOG_WARN;
        return true;
    }
    return false;
}

int logger_init(const char *file_path)
{
    if (file_path == NULL)
        return 0;

    /* Simple size based rotation: keep one previous log file. */
    struct stat st;
    if (stat(file_path, &st) == 0 && st.st_size > TS_LOG_ROTATE_BYTES) {
        char old_path[300];
        snprintf(old_path, sizeof old_path, "%s.old", file_path);
        remove(old_path);
        rename(file_path, old_path);
    }

    FILE *f = fopen(file_path, "a");
    if (f == NULL)
        return errno;

    char when[40];
    ts_wall_time_text(when, sizeof when, true);
    pthread_mutex_lock(&g_log.lock);
    g_log.file = f;
    ts_strlcpy(g_log.path, file_path, sizeof g_log.path);
    fprintf(f, "\n===== %s %s session started %s (pid %ld) =====\n", TS_APP_NAME,
            TS_APP_VERSION, when, ts_process_id());
    fflush(f);
    pthread_mutex_unlock(&g_log.lock);
    return 0;
}

void logger_flush(void)
{
    pthread_mutex_lock(&g_log.lock);
    if (g_log.file != NULL)
        fflush(g_log.file);
    g_log.since_flush = 0;
    pthread_mutex_unlock(&g_log.lock);
}

void logger_shutdown(void)
{
    pthread_mutex_lock(&g_log.lock);
    if (g_log.file != NULL) {
        fprintf(g_log.file, "===== session ended =====\n");
        fclose(g_log.file);
        g_log.file = NULL;
    }
    pthread_mutex_unlock(&g_log.lock);
}

void logger_set_level(ts_log_sink_t sink, ts_log_level_t level)
{
    if (sink < TS_LOG_SINK_COUNT)
        atomic_store(&g_levels[sink], (int)level);
}

ts_log_level_t logger_get_level(ts_log_sink_t sink)
{
    if (sink >= TS_LOG_SINK_COUNT)
        return TS_LOG_OFF;
    return (ts_log_level_t)atomic_load(&g_levels[sink]);
}

void logger_set_thread_name(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t_thread_name, sizeof t_thread_name, fmt, ap);
    va_end(ap);
}

const char *logger_thread_name(void)
{
    return t_thread_name[0] != '\0' ? t_thread_name : "-";
}

void ts_log(ts_log_level_t level, const char *module, const char *fmt, ...)
{
    if ((int)level < TS_LOG_DEBUG || level > TS_LOG_ERROR)
        return;
    bool to_mem = (int)level >= atomic_load(&g_levels[TS_LOG_SINK_MEMORY]);
    bool to_file = (int)level >= atomic_load(&g_levels[TS_LOG_SINK_FILE]);
    bool to_console = (int)level >= atomic_load(&g_levels[TS_LOG_SINK_CONSOLE]);
    if (!to_mem && !to_file && !to_console)
        return;

    /* Build the entry outside the critical section. */
    ts_log_entry_t entry;
    char full_time[40];
    ts_wall_time_text(full_time, sizeof full_time, true);
    ts_strlcpy(entry.time_text, full_time + 11, sizeof entry.time_text); /* HH:MM:SS.mmm */
    entry.level = level;
    ts_strlcpy(entry.thread, logger_thread_name(), sizeof entry.thread);
    ts_strlcpy(entry.module, module != NULL ? module : "-", sizeof entry.module);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(entry.message, sizeof entry.message, fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&g_log.lock);
    entry.seq = ++g_log.seq;
    g_log.level_counts[level]++;
    if (to_mem) {
        g_log.ring[g_log.next] = entry;
        g_log.next = (g_log.next + 1) % TS_LOG_RING_CAPACITY;
        if (g_log.count < TS_LOG_RING_CAPACITY)
            g_log.count++;
    }
    if (to_file && g_log.file != NULL) {
        fprintf(g_log.file, "%s [%-5s] [%s] [%s] %s\n", full_time, LEVEL_NAMES[level],
                entry.thread, entry.module, entry.message);
        if (++g_log.since_flush >= TS_LOG_FLUSH_EVERY || level >= TS_LOG_WARN) {
            fflush(g_log.file);
            g_log.since_flush = 0;
        }
    }
    if (to_console) {
        fprintf(stdout, "%s [%-5s] [%-11s] [%s] %s\n", entry.time_text, LEVEL_NAMES[level],
                entry.thread, entry.module, entry.message);
        fflush(stdout);
    }
    pthread_mutex_unlock(&g_log.lock);
}

size_t logger_snapshot(ts_log_entry_t *out, size_t max, ts_log_level_t min_level)
{
    size_t copied = 0;
    pthread_mutex_lock(&g_log.lock);
    size_t oldest = (g_log.next + TS_LOG_RING_CAPACITY - g_log.count) % TS_LOG_RING_CAPACITY;
    size_t matching = 0;
    for (size_t i = 0; i < g_log.count; i++) {
        const ts_log_entry_t *e = &g_log.ring[(oldest + i) % TS_LOG_RING_CAPACITY];
        if (e->level >= min_level)
            matching++;
    }
    size_t skip = matching > max ? matching - max : 0;
    for (size_t i = 0; i < g_log.count && copied < max; i++) {
        const ts_log_entry_t *e = &g_log.ring[(oldest + i) % TS_LOG_RING_CAPACITY];
        if (e->level < min_level)
            continue;
        if (skip > 0) {
            skip--;
            continue;
        }
        out[copied++] = *e;
    }
    pthread_mutex_unlock(&g_log.lock);
    return copied;
}

uint64_t logger_last_seq(void)
{
    pthread_mutex_lock(&g_log.lock);
    uint64_t s = g_log.seq;
    pthread_mutex_unlock(&g_log.lock);
    return s;
}

uint64_t logger_total_count(ts_log_level_t level)
{
    if ((int)level < 0 || level > TS_LOG_ERROR)
        return 0;
    pthread_mutex_lock(&g_log.lock);
    uint64_t c = g_log.level_counts[level];
    pthread_mutex_unlock(&g_log.lock);
    return c;
}

const char *logger_file_path(void)
{
    /* The path is written once by logger_init() before threads start. */
    return g_log.path[0] != '\0' ? g_log.path : "(none)";
}
