/*
 * runtime.h - Process-wide runtime state: signal handling and cooperative
 * cancellation.
 *
 * SIGINT/SIGTERM handlers only store into a volatile sig_atomic_t flag (the
 * only thing that is async-signal-safe). Long running loops poll
 * ts_cancel_requested() and stop cooperatively; no thread is ever killed
 * with pthread_cancel().
 */
#ifndef TS_RUNTIME_H
#define TS_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

void        runtime_init(int argc, char **argv);
const char *runtime_argv0(void);
int         runtime_install_signal_handlers(void);

/* True after SIGINT/SIGTERM: the whole application should exit gracefully. */
bool runtime_interrupted(void);
int  runtime_last_signal(void);
void runtime_clear_interrupt(void);

/* Cancellation of the currently running demo (Esc in the TUI, or a signal). */
bool ts_cancel_requested(void);
void ts_request_cancel(void);
void ts_clear_cancel(void);

/*
 * Interruptible pause used to simulate work or pace visual demos. Sleeps in
 * short slices and returns false as soon as cancellation is requested.
 */
bool ts_pause_ms(uint64_t ms);
bool ts_pause_us(uint64_t us);

#endif /* TS_RUNTIME_H */
