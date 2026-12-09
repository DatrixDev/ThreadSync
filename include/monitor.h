/*
 * monitor.h - Logical thread registry and resource view shared with the UI.
 *
 * Worker threads never call curses. Instead they publish their LOGICAL state
 * (as tracked by ThreadSync itself: "waiting for mutex", "inside critical
 * section", ...) into this registry. The UI thread periodically copies the
 * whole registry with monitor_snapshot() and renders the copy.
 *
 * IMPORTANT: these states are application-level states. They are NOT read
 * from the NetBSD kernel scheduler (a thread shown as RUNNING may actually be
 * preempted by the kernel at that moment).
 *
 * Locking: one mutex protects the registry; it is a LEAF lock (the monitor
 * never calls other modules while holding it), so demos may update the
 * monitor while they hold their own locks. Progress counters are C11 atomics.
 */
#ifndef TS_MONITOR_H
#define TS_MONITOR_H

#include "common.h"

typedef enum {
    TS_THREAD_NEW = 0,   /* registered, not started yet               */
    TS_THREAD_RUNNING,   /* executing application code                */
    TS_THREAD_WAITING,   /* blocked on a lock / semaphore / condition */
    TS_THREAD_CRITICAL,  /* inside a critical section / holds resource*/
    TS_THREAD_SLEEPING,  /* simulated work or think time              */
    TS_THREAD_FINISHED,  /* thread function returned                  */
    TS_THREAD_JOINED,    /* creator joined the thread                 */
    TS_THREAD_ABORTED,   /* gave up (cancelled / deadlock victim)     */
    TS_THREAD_STATE_COUNT
} ts_thread_state_t;

typedef struct {
    int               id;                   /* logical id, 1-based    */
    char              name[TS_NAME_LEN];
    char              role[TS_ROLE_LEN];
    ts_thread_state_t state;
    char              detail[TS_DETAIL_LEN];
    uint64_t          ops;
    uint64_t          wait_ns;
    uint64_t          created_ns;
    uint64_t          state_since_ns;
} ts_thread_info_t;

typedef struct {
    char label[96];
    long value;
    long max;
} ts_gauge_t;

typedef struct {
    char     scenario[64];
    char     status[TS_STATUS_LEN];
    uint64_t progress_done;
    uint64_t progress_total;
    uint64_t scenario_start_ns;
    uint64_t now_ns;
    uint64_t generation;

    int              thread_count;
    ts_thread_info_t threads[TS_MONITOR_MAX_THREADS];

    int        gauge_count;
    ts_gauge_t gauges[TS_MONITOR_MAX_GAUGES];

    char cells_label[96];
    int  cell_count;
    long cells[TS_MONITOR_MAX_CELLS];   /* -1 = empty cell */
    int  cell_head;
    int  cell_tail;

    int  note_count;
    char notes[TS_MONITOR_MAX_NOTES][TS_MONITOR_NOTE_LEN];
} ts_monitor_snapshot_t;

void monitor_reset(const char *scenario);
void monitor_set_enabled(bool enabled);
bool monitor_is_enabled(void);

/* Returns a logical id (>0) or -1 when disabled/full. All calls accept -1. */
int  monitor_register(const char *role, const char *name_fmt, ...) TS_PRINTF_LIKE(2, 3);
void monitor_set_state(int id, ts_thread_state_t state, const char *detail_fmt, ...)
    TS_PRINTF_LIKE(3, 4);
void monitor_set_state_keep(int id, ts_thread_state_t state);
void monitor_add_ops(int id, uint64_t n);
void monitor_add_wait(int id, uint64_t ns);

void monitor_set_gauge(int index, const char *label, long value, long max);
void monitor_set_cells(const char *label, const long *cells, int count, int head, int tail);
void monitor_set_note(int index, const char *fmt, ...) TS_PRINTF_LIKE(2, 3);
void monitor_clear_notes(void);

void monitor_set_progress(uint64_t done, uint64_t total);
void monitor_add_progress(uint64_t delta);
void monitor_set_status(const char *fmt, ...) TS_PRINTF_LIKE(1, 2);

void        monitor_snapshot(ts_monitor_snapshot_t *out);
const char *monitor_state_name(ts_thread_state_t state);

#endif /* TS_MONITOR_H */
