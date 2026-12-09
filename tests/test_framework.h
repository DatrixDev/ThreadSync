/*
 * test_framework.h - Minimal unit test helpers for ThreadSync.
 *
 *   TF_CHECK(cond, fmt, ...)   prints [PASS] or [FAIL] and counts it
 *   tf_begin(name, seconds)    starts a WATCHDOG thread: if the test binary
 *                              is still running after `seconds`, it prints a
 *                              FAIL line and terminates the process with
 *                              _Exit(3). A deadlocked test therefore never
 *                              hangs the test run.
 *   tf_end()                   prints the summary, returns the exit status
 *
 * Header-only on purpose: every test binary includes it exactly once.
 */
#ifndef TS_TEST_FRAMEWORK_H
#define TS_TEST_FRAMEWORK_H

#include "common.h"
#include "logger.h"
#include "monitor.h"
#include "platform.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>

static int         tf_passed = 0;
static int         tf_failed = 0;
static const char *tf_name = "test";
static atomic_bool tf_finished = false;
static int         tf_timeout_s = 60;

static void tf_check(bool ok, const char *expr, const char *file, int line, const char *fmt, ...)
    TS_PRINTF_LIKE(5, 6);

static void tf_check(bool ok, const char *expr, const char *file, int line, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (ok) {
        tf_passed++;
        printf("  [PASS] %s\n", msg);
    } else {
        tf_failed++;
        printf("  [FAIL] %s\n         (%s at %s:%d)\n", msg, expr, file, line);
    }
    fflush(stdout);
}

#define TF_CHECK(cond, ...) tf_check((cond) ? true : false, #cond, __FILE__, __LINE__, __VA_ARGS__)

#define TF_SECTION(title)                     \
    do {                                      \
        printf("\n-- %s\n", (title));         \
        fflush(stdout);                       \
    } while (0)

static void *tf_watchdog(void *arg)
{
    (void)arg;
    uint64_t deadline = ts_now_ns() + (uint64_t)tf_timeout_s * TS_NS_PER_SEC;
    while (!atomic_load(&tf_finished)) {
        if (ts_now_ns() >= deadline) {
            printf("\n  [FAIL] WATCHDOG: %s did not finish within %d s "
                   "(possible deadlock) - aborting this test binary\n",
                   tf_name, tf_timeout_s);
            fflush(stdout);
            _Exit(3);
        }
        ts_sleep_ms(50);
    }
    return NULL;
}

static void tf_begin(const char *name, int timeout_s)
{
    pthread_t t;
    tf_name = name;
    tf_timeout_s = timeout_s;
    setvbuf(stdout, NULL, _IOLBF, 0);
    logger_init(NULL); /* memory only: tests do not touch logs/ */
    logger_set_level(TS_LOG_SINK_CONSOLE, TS_LOG_OFF);
    logger_set_level(TS_LOG_SINK_MEMORY, TS_LOG_DEBUG);
    logger_set_thread_name("Test");
    printf("==== %s (watchdog %d s) ====\n", name, timeout_s);
    if (pthread_create(&t, NULL, tf_watchdog, NULL) == 0)
        pthread_detach(t);
    else
        printf("  [WARN] watchdog thread could not be created\n");
}

static int tf_end(void)
{
    atomic_store(&tf_finished, true);
    printf("\n==== %s: %d passed, %d failed -> %s ====\n", tf_name, tf_passed, tf_failed,
           tf_failed == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    logger_shutdown();
    return tf_failed == 0 ? 0 : 1;
}

#endif /* TS_TEST_FRAMEWORK_H */
