/*
 * monitor.c - Logical thread registry and resource view (see monitor.h).
 *
 * Producers of information: demo threads (many, concurrent).
 * Consumer: the UI thread, through monitor_snapshot().
 * One mutex makes every update and every snapshot atomic as a whole, so the
 * UI never renders a half-written record. Formatting is done outside the
 * lock to keep the critical sections short.
 */
#include "monitor.h"

#include "platform.h"

#include <stdarg.h>
#include <stdatomic.h>

static struct {
    pthread_mutex_t  lock;
    char             scenario[64];
    char             status[TS_STATUS_LEN];
    uint64_t         start_ns;
    uint64_t         generation;
    int              thread_count;
    ts_thread_info_t threads[TS_MONITOR_MAX_THREADS];
    int              gauge_count;
    ts_gauge_t       gauges[TS_MONITOR_MAX_GAUGES];
    char             cells_label[32];
    int              cell_count;
    long             cells[TS_MONITOR_MAX_CELLS];
    int              cell_head;
    int              cell_tail;
    int              note_count;
    char             notes[TS_MONITOR_MAX_NOTES][TS_MONITOR_NOTE_LEN];
} g_mon = { .lock = PTHREAD_MUTEX_INITIALIZER };

static atomic_bool          g_enabled = true;
static atomic_uint_fast64_t g_progress_done = 0;
static atomic_uint_fast64_t g_progress_total = 0;

static const char *const STATE_NAMES[TS_THREAD_STATE_COUNT] = {
    "MỚI", "ĐANG CHẠY", "ĐANG CHỜ", "GIỮ KHÓA", "ĐANG NGỦ", "ĐÃ XONG", "ĐÃ THU HỒI", "ĐÃ DỪNG"
};

const char *monitor_state_name(ts_thread_state_t state)
{
    if ((int)state < 0 || state >= TS_THREAD_STATE_COUNT)
        return "?";
    return STATE_NAMES[state];
}

void monitor_set_enabled(bool enabled) { atomic_store(&g_enabled, enabled); }
bool monitor_is_enabled(void) { return atomic_load(&g_enabled); }

void monitor_reset(const char *scenario)
{
    uint64_t now = ts_now_ns();
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(g_mon.scenario, scenario != NULL ? scenario : "", sizeof g_mon.scenario);
    g_mon.status[0] = '\0';
    g_mon.start_ns = now;
    g_mon.generation++;
    g_mon.thread_count = 0;
    g_mon.gauge_count = 0;
    g_mon.cell_count = 0;
    g_mon.cell_head = g_mon.cell_tail = 0;
    g_mon.cells_label[0] = '\0';
    g_mon.note_count = 0;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
    atomic_store(&g_progress_done, 0);
    atomic_store(&g_progress_total, 0);
}

int monitor_register(const char *role, const char *name_fmt, ...)
{
    if (!atomic_load(&g_enabled))
        return -1;
    char name[TS_NAME_LEN];
    va_list ap;
    va_start(ap, name_fmt);
    vsnprintf(name, sizeof name, name_fmt, ap);
    va_end(ap);
    uint64_t now = ts_now_ns();

    int id = -1;
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    if (g_mon.thread_count < TS_MONITOR_MAX_THREADS) {
        ts_thread_info_t *t = &g_mon.threads[g_mon.thread_count];
        memset(t, 0, sizeof *t);
        id = ++g_mon.thread_count;
        t->id = id;
        ts_strlcpy(t->name, name, sizeof t->name);
        ts_strlcpy(t->role, role != NULL ? role : "", sizeof t->role);
        t->state = TS_THREAD_NEW;
        ts_strlcpy(t->detail, "Đã tạo", sizeof t->detail);
        t->created_ns = now;
        t->state_since_ns = now;
    }
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
    return id;
}

static ts_thread_info_t *slot_locked(int id)
{
    if (id <= 0 || id > g_mon.thread_count)
        return NULL;
    return &g_mon.threads[id - 1];
}

void monitor_set_state(int id, ts_thread_state_t state, const char *detail_fmt, ...)
{
    if (id <= 0)
        return;
    char detail[TS_DETAIL_LEN];
    va_list ap;
    va_start(ap, detail_fmt);
    vsnprintf(detail, sizeof detail, detail_fmt, ap);
    va_end(ap);
    uint64_t now = ts_now_ns();

    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_thread_info_t *t = slot_locked(id);
    if (t != NULL) {
        if (t->state != state)
            t->state_since_ns = now;
        t->state = state;
        ts_strlcpy(t->detail, detail, sizeof t->detail);
    }
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_set_state_keep(int id, ts_thread_state_t state)
{
    if (id <= 0)
        return;
    uint64_t now = ts_now_ns();
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_thread_info_t *t = slot_locked(id);
    if (t != NULL) {
        if (t->state != state)
            t->state_since_ns = now;
        t->state = state;
    }
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_add_ops(int id, uint64_t n)
{
    if (id <= 0)
        return;
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_thread_info_t *t = slot_locked(id);
    if (t != NULL)
        t->ops += n;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_add_wait(int id, uint64_t ns)
{
    if (id <= 0)
        return;
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_thread_info_t *t = slot_locked(id);
    if (t != NULL)
        t->wait_ns += ns;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_set_gauge(int index, const char *label, long value, long max)
{
    if (!atomic_load(&g_enabled) || index < 0 || index >= TS_MONITOR_MAX_GAUGES)
        return;
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(g_mon.gauges[index].label, label, sizeof g_mon.gauges[index].label);
    g_mon.gauges[index].value = value;
    g_mon.gauges[index].max = max;
    if (g_mon.gauge_count < index + 1)
        g_mon.gauge_count = index + 1;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_set_cells(const char *label, const long *cells, int count, int head, int tail)
{
    if (!atomic_load(&g_enabled))
        return;
    if (count > TS_MONITOR_MAX_CELLS)
        count = TS_MONITOR_MAX_CELLS;
    if (count < 0)
        count = 0;
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(g_mon.cells_label, label, sizeof g_mon.cells_label);
    memcpy(g_mon.cells, cells, (size_t)count * sizeof cells[0]);
    g_mon.cell_count = count;
    g_mon.cell_head = head;
    g_mon.cell_tail = tail;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_set_note(int index, const char *fmt, ...)
{
    if (!atomic_load(&g_enabled) || index < 0 || index >= TS_MONITOR_MAX_NOTES)
        return;
    char text[TS_MONITOR_NOTE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(g_mon.notes[index], text, sizeof g_mon.notes[index]);
    if (g_mon.note_count < index + 1)
        g_mon.note_count = index + 1;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_clear_notes(void)
{
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    g_mon.note_count = 0;
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_set_progress(uint64_t done, uint64_t total)
{
    atomic_store(&g_progress_total, total);
    atomic_store(&g_progress_done, done);
}

void monitor_add_progress(uint64_t delta)
{
    atomic_fetch_add_explicit(&g_progress_done, delta, memory_order_relaxed);
}

void monitor_set_status(const char *fmt, ...)
{
    char text[TS_STATUS_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(g_mon.status, text, sizeof g_mon.status);
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
}

void monitor_snapshot(ts_monitor_snapshot_t *out)
{
    TS_PT_CHECK(pthread_mutex_lock(&g_mon.lock));
    ts_strlcpy(out->scenario, g_mon.scenario, sizeof out->scenario);
    ts_strlcpy(out->status, g_mon.status, sizeof out->status);
    out->scenario_start_ns = g_mon.start_ns;
    out->generation = g_mon.generation;
    out->thread_count = g_mon.thread_count;
    memcpy(out->threads, g_mon.threads, (size_t)g_mon.thread_count * sizeof g_mon.threads[0]);
    out->gauge_count = g_mon.gauge_count;
    memcpy(out->gauges, g_mon.gauges, sizeof g_mon.gauges);
    ts_strlcpy(out->cells_label, g_mon.cells_label, sizeof out->cells_label);
    out->cell_count = g_mon.cell_count;
    memcpy(out->cells, g_mon.cells, (size_t)g_mon.cell_count * sizeof g_mon.cells[0]);
    out->cell_head = g_mon.cell_head;
    out->cell_tail = g_mon.cell_tail;
    out->note_count = g_mon.note_count;
    memcpy(out->notes, g_mon.notes, sizeof g_mon.notes);
    TS_PT_CHECK(pthread_mutex_unlock(&g_mon.lock));
    out->progress_done = atomic_load(&g_progress_done);
    out->progress_total = atomic_load(&g_progress_total);
    out->now_ns = ts_now_ns();
}
