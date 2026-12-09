/*
 * runtime.c - Signal handling, cooperative cancellation and fatal errors.
 *
 * The signal handler only writes lock-free atomic integers, which
 * is the async-signal-safe way to communicate with the rest of the program.
 * No printf, no malloc, no locks inside the handler.
 */
#include "runtime.h"

#include "common.h"
#include "platform.h"

#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "Xử lý tín hiệu yêu cầu kiểu int nguyên tử không dùng khóa");
static atomic_int g_signal_flag = 0;
static atomic_int g_signal_number = 0;
static atomic_bool           g_cancel = false;
static const char           *g_argv0 = "threadsync";

static void on_terminate_signal(int signo)
{
    g_signal_number = signo;
    g_signal_flag = 1;
}

void runtime_init(int argc, char **argv)
{
    if (argc > 0 && argv != NULL && argv[0] != NULL)
        g_argv0 = argv[0];
}

const char *runtime_argv0(void) { return g_argv0; }

int runtime_install_signal_handlers(void)
{
#if TS_HOST_IS_WINDOWS
    /* Development host: only ISO C signal() is available. */
    if (signal(SIGINT, on_terminate_signal) == SIG_ERR)
        return errno;
    if (signal(SIGTERM, on_terminate_signal) == SIG_ERR)
        return errno;
    return 0;
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_terminate_signal;
    sigemptyset(&sa.sa_mask);
    /* No SA_RESTART: a blocking read() in the CLI returns EINTR so that the
     * interactive loops notice Ctrl+C and shut down gracefully. */
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) != 0)
        return errno;
    if (sigaction(SIGTERM, &sa, NULL) != 0)
        return errno;

    /* Writing to a closed pipe must produce EPIPE, not kill the process. */
    struct sigaction ignore;
    memset(&ignore, 0, sizeof ignore);
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, NULL) != 0)
        return errno;
    return 0;
#endif
}

bool runtime_interrupted(void) { return g_signal_flag != 0; }
int  runtime_last_signal(void) { return (int)g_signal_number; }

void runtime_clear_interrupt(void)
{
    /* Called by the interactive menu after a run was stopped with Ctrl+C,
     * so the next run starts clean. */
    g_signal_flag = 0;
#if TS_HOST_IS_WINDOWS
    signal(SIGINT, on_terminate_signal); /* MS CRT resets the handler */
#endif
}

bool ts_cancel_requested(void)
{
    return g_signal_flag != 0 || atomic_load_explicit(&g_cancel, memory_order_acquire);
}

void ts_request_cancel(void) { atomic_store_explicit(&g_cancel, true, memory_order_release); }
void ts_clear_cancel(void) { atomic_store_explicit(&g_cancel, false, memory_order_release); }

bool ts_pause_us(uint64_t us)
{
    const uint64_t slice_us = 10000; /* 10 ms: bounded cancellation latency */
    while (us > 0) {
        if (ts_cancel_requested())
            return false;
        uint64_t step = us < slice_us ? us : slice_us;
        ts_sleep_us(step);
        us -= step;
    }
    return !ts_cancel_requested();
}

bool ts_pause_ms(uint64_t ms) { return ts_pause_us(ms * 1000ULL); }

_Noreturn void ts_fatal(const char *file, int line, const char *fmt, ...)
{
    /* Deliberately does not use the logger: the failure may have happened
     * while the logger mutex was held. */
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n[FATAL] %s:%d: %s\n", file, line, msg);
    fflush(stderr);
    abort();
}
