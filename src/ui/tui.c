/*
 * tui.c - curses Terminal User Interface.
 *
 * Threading rule: ONLY the UI thread (the thread that called tui_run) calls
 * curses. A module runs in a separate "runner" thread; worker threads only
 * publish their state to the monitor (monitor.c) and the logger. The UI
 * thread wakes up every TS_TUI_REFRESH_MS milliseconds (getch timeout), takes
 * a snapshot of the monitor and redraws. No curses call is ever made while
 * a monitor/logger lock is held, and no application lock is held while
 * drawing.
 *
 * Portability: only X/Open curses functions are used (newterm, cbreak,
 * noecho, keypad, timeout, curs_set, mvaddnstr, attron, start_color,
 * init_pair, getch). ncurses-only calls are guarded.
 */
#include "tui.h"

#if defined(TS_NO_CURSES)

bool tui_compiled_in(void) { return false; }
int  tui_run(void) { return -1; }

#else

#include "common.h"
#include "logger.h"
#include "modules.h"
#include "monitor.h"
#include "platform.h"
#include "report.h"
#include "runtime.h"
#include "task_manager.h"
#include "task_shell.h"

#include <curses.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>

#define MOD "TUI"

bool tui_compiled_in(void) { return true; }

/* curses attributes are unsigned (attr_t/chtype); the code combines them as
 * int, which is what attron() takes in X/Open curses. */
#define TA_BOLD      ((int)A_BOLD)
#define TA_REVERSE   ((int)A_REVERSE)
#define TA_DIM       ((int)A_DIM)
#define TA_UNDERLINE ((int)A_UNDERLINE)

/* ---------------- colors and drawing helpers ---------------- */

enum {
    CP_HEADER = 1, CP_RUNNING, CP_WAITING, CP_CRITICAL, CP_SLEEPING, CP_FINISHED, CP_ABORTED,
    CP_GOOD, CP_BAD, CP_WARN, CP_NOTE, CP_SELECT, CP_BAR, CP_TITLE
};

static bool g_colors = false;

static int color(int pair)
{
    return g_colors ? (int)COLOR_PAIR(pair) : 0;
}

static void init_colors(void)
{
    if (!has_colors())
        return;
    if (start_color() == ERR)
        return;
    short bg = COLOR_BLACK;
#if defined(NCURSES_VERSION) || defined(__NetBSD__)
    if (use_default_colors() == OK)
        bg = -1; /* keep the terminal's own background */
#endif
    init_pair(CP_HEADER, COLOR_BLACK, COLOR_CYAN);
    init_pair(CP_RUNNING, COLOR_GREEN, bg);
    init_pair(CP_WAITING, COLOR_YELLOW, bg);
    init_pair(CP_CRITICAL, COLOR_MAGENTA, bg);
    init_pair(CP_SLEEPING, COLOR_BLUE, bg);
    init_pair(CP_FINISHED, COLOR_CYAN, bg);
    init_pair(CP_ABORTED, COLOR_RED, bg);
    init_pair(CP_GOOD, COLOR_GREEN, bg);
    init_pair(CP_BAD, COLOR_RED, bg);
    init_pair(CP_WARN, COLOR_YELLOW, bg);
    init_pair(CP_NOTE, COLOR_CYAN, bg);
    init_pair(CP_SELECT, COLOR_BLACK, COLOR_WHITE);
    init_pair(CP_BAR, COLOR_GREEN, bg);
    init_pair(CP_TITLE, COLOR_CYAN, bg);
    g_colors = true;
}

static void put(int y, int x, int attr, const char *fmt, ...) TS_PRINTF_LIKE(4, 5);

/* Prints a formatted string clipped to the screen width. */
static void put(int y, int x, int attr, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (y < 0 || y >= LINES || x >= COLS)
        return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (attr)
        attron(attr);
    /* All localized labels use NFC UTF-8, one column per Vietnamese letter. */
    size_t bytes = 0;
    for (int col = x; col < COLS && buf[bytes]; ++col) {
        unsigned char c = (unsigned char)buf[bytes];
        size_t n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if (bytes + n >= sizeof buf || memchr(buf + bytes, 0, n))
            break;
        bytes += n;
    }
    mvaddnstr(y, x, buf, (int)bytes);
    if (attr)
        attroff(attr);
}

static void fill_line(int y, int attr)
{
    if (attr)
        attron(attr);
    for (int x = 0; x < COLS; x++)
        mvaddch(y, x, ' ');
    if (attr)
        attroff(attr);
}

static void header(const char *left, const char *right)
{
    int a = g_colors ? color(CP_HEADER) : TA_REVERSE;
    fill_line(0, a);
    put(0, 1, a | TA_BOLD, "%s", left);
    if (right != NULL) {
        int x = COLS - (int)strlen(right) - 1;
        if (x > (int)strlen(left) + 2)
            put(0, x, a, "%s", right);
    }
}

static void footer(const char *keys)
{
    int a = g_colors ? color(CP_HEADER) : TA_REVERSE;
    fill_line(LINES - 1, a);
    put(LINES - 1, 1, a, "%s", keys);
}

static void bar(int y, int x, int width, double fraction, int attr)
{
    if (width < 3)
        return;
    if (fraction < 0) fraction = 0;
    if (fraction > 1) fraction = 1;
    int filled = (int)(fraction * (width - 2) + 0.5);
    char buf[256];
    if (width > (int)sizeof buf - 1)
        width = (int)sizeof buf - 1;
    buf[0] = '[';
    for (int i = 1; i < width - 1; i++)
        buf[i] = i - 1 < filled ? '#' : '.';
    buf[width - 1] = ']';
    buf[width] = '\0';
    put(y, x, attr, "%s", buf);
}

static int state_attr(ts_thread_state_t s)
{
    switch (s) {
    case TS_THREAD_RUNNING:  return color(CP_RUNNING) | TA_BOLD;
    case TS_THREAD_WAITING:  return color(CP_WAITING) | TA_BOLD;
    case TS_THREAD_CRITICAL: return color(CP_CRITICAL) | TA_BOLD;
    case TS_THREAD_SLEEPING: return color(CP_SLEEPING);
    case TS_THREAD_FINISHED:
    case TS_THREAD_JOINED:   return color(CP_FINISHED);
    case TS_THREAD_ABORTED:  return color(CP_ABORTED) | TA_BOLD;
    default:                 return 0;
    }
}

static bool is_enter(int ch) { return ch == '\n' || ch == '\r' || ch == KEY_ENTER; }
static bool is_back(int ch) { return ch == 'q' || ch == 'Q' || ch == 27; }
static bool is_backspace(int ch) { return ch == KEY_BACKSPACE || ch == 127 || ch == 8; }

static bool too_small(void)
{
    if (LINES >= TS_TUI_MIN_ROWS && COLS >= TS_TUI_MIN_COLS)
        return false;
    erase();
    put(0, 0, TA_BOLD, "Cửa sổ quá nhỏ: %dx%d", COLS, LINES);
    put(1, 0, 0, "ThreadSync cần ít nhất %dx%d.", TS_TUI_MIN_COLS, TS_TUI_MIN_ROWS);
    put(2, 0, 0, "Hãy mở rộng cửa sổ hoặc nhấn q để thoát.");
    refresh();
    return true;
}

/* ---------------- UI state (UI thread only) ---------------- */

#define TS_TUI_INPUT_LEN 160

typedef enum { SCR_MENU, SCR_PARAMS, SCR_RUN, SCR_REPORT, SCR_LOGS, SCR_TASKS, SCR_HELP } screen_t;

typedef struct {
    const ts_module_t *module;
    ts_param_values_t  values;
    ts_report_t       *report;
    int                rc;
    atomic_bool        done;
} runner_t;

static struct {
    screen_t           screen;
    screen_t           help_return;
    const ts_module_t *mods;
    int                nmods;
    int                sel_module;
    ts_param_values_t  values[16];
    int                sel_param;
    bool               editing;
    char               input[TS_TUI_INPUT_LEN];
    int                input_len;
    char               flash[128];
    uint64_t           flash_until;
    /* runner */
    runner_t           run;
    pthread_t          run_thread;
    bool               running;
    bool               have_report;
    uint64_t           run_start_ns;
    uint64_t           run_end_ns;
    int                report_top;
    /* logs */
    int                log_level;
    int                log_offset;     /* lines scrolled up from the newest */
    /* task system */
    taskmgr_t         *tm;
    char               msgs[64][128];
    int                msg_count;
    bool               cmd_mode;
} ui;

static ts_monitor_snapshot_t g_snap;              /* UI thread only */
static ts_log_entry_t        g_logs[TS_LOG_RING_CAPACITY];

static void ui_flash(const char *fmt, ...) TS_PRINTF_LIKE(1, 2);
static void ui_flash(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ui.flash, sizeof ui.flash, fmt, ap);
    va_end(ap);
    ui.flash_until = ts_now_ns() + 3 * TS_NS_PER_SEC;
}

static void draw_flash(int y)
{
    if (ui.flash[0] != '\0' && ts_now_ns() < ui.flash_until)
        put(y, 1, color(CP_WARN) | TA_BOLD, "%s", ui.flash);
}

static const ts_module_t *current_module(void)
{
    return &ui.mods[ui.sel_module];
}

/* ---------------- runner thread ---------------- */

static void *runner_main(void *p)
{
    runner_t *r = p;
    logger_set_thread_name("Luồng điều khiển");
    r->rc = modules_execute(r->module, &r->values, r->report);
    atomic_store(&r->done, true);
    return NULL;
}

static void start_run(void)
{
    const ts_module_t *m = current_module();
    if (ui.running)
        return;
    if (ui.run.report == NULL)
        ui.run.report = calloc(1, sizeof *ui.run.report);
    if (ui.run.report == NULL) {
        ui_flash("Không đủ bộ nhớ");
        return;
    }
    ui.run.module = m;
    ui.run.values = ui.values[ui.sel_module];
    ui.run.rc = 0;
    atomic_store(&ui.run.done, false);
    ts_clear_cancel();
    monitor_reset(m->title); /* clear the previous picture before the first frame */
    int rc = pthread_create(&ui.run_thread, NULL, runner_main, &ui.run);
    if (rc != 0) {
        ui_flash("Không thể tạo luồng điều khiển (lỗi %d)", rc);
        return;
    }
    ui.running = true;
    ui.have_report = false;
    ui.run_start_ns = ts_now_ns();
    ui.report_top = 0;
    ui.screen = SCR_RUN;
}

/* Joins the runner once it has signalled completion (never blocks long). */
static void poll_run(void)
{
    if (ui.running && atomic_load(&ui.run.done)) {
        TS_PT_CHECK(pthread_join(ui.run_thread, NULL));
        ui.running = false;
        ui.have_report = true;
        ui.run_end_ns = ts_now_ns();
    }
}

static void stop_run_blocking(void)
{
    if (!ui.running)
        return;
    ts_request_cancel(); /* cooperative: every module checks it */
    TS_PT_CHECK(pthread_join(ui.run_thread, NULL));
    ui.running = false;
    ui.have_report = true;
    ui.run_end_ns = ts_now_ns();
}

/* ---------------- screen: main menu ---------------- */

static void draw_menu(void)
{
    char os[96];
    ts_os_description(os, sizeof os);
    header("ThreadSync " TS_APP_VERSION " - Đa luồng và đồng bộ hóa trên NetBSD", os);
    static const char *const names[] = {
        "Tạo và quản lý luồng", "Đơn luồng và đa luồng", "Tranh chấp và mất cập nhật",
        "Đồng bộ bằng mutex", "Đồng bộ bằng semaphore", "Biến điều kiện",
        "Bên tạo và bên tiêu thụ", "Luồng đọc và luồng ghi", "Phát hiện và ngăn bế tắc",
        "Nhóm luồng", "Hệ thống xử lý tác vụ", "Đo hiệu năng",
        "Thông tin hệ thống", "Xem nhật ký"
    };
    static const char *const summaries[] = {
        "Tạo, chờ và tách luồng", "So sánh thời gian", "Cập nhật bị mất",
        "Khóa và vùng tới hạn", "Giới hạn tài nguyên", "Chờ và báo hiệu",
        "Hàng đợi có giới hạn", "Nhiều luồng đọc, một luồng ghi", "Đồ thị chờ và thứ tự khóa",
        "Luồng xử lý và hàng đợi", "Gửi tác vụ, xem kết quả và thống kê", "Đo thời gian và xuất CSV",
        "Hệ điều hành, CPU và POSIX", "Các sự kiện gần đây"
    };
    put(2, 2, color(CP_TITLE) | TA_BOLD, "Chọn chức năng:");
    int top = 3;
    for (int i = 0; i < ui.nmods && top + i < LINES - 6; i++) {
        const ts_module_t *m = &ui.mods[i];
        int a = i == ui.sel_module ? (g_colors ? color(CP_SELECT) : TA_REVERSE) : 0;
        put(top + i, 2, a, " %2d. %s", m->number, names[i]);
        put(top + i, 41, a, "%s", summaries[i]);
    }
    const ts_module_t *m = current_module();
    int y = LINES - 5;
    for (const char *const *d = m->description; d != NULL && *d != NULL && y < LINES - 2; d++)
        put(y++, 2, color(CP_NOTE), "%s", *d);
    draw_flash(LINES - 2);
    footer("↑/↓ chọn  Enter mở  1-9 chọn nhanh  ? trợ giúp  q thoát");
}

static void open_module(void)
{
    const ts_module_t *m = current_module();
    ui.sel_param = 0;
    ui.editing = false;
    if (m->kind == TS_MODULE_LOGS) {
        ui.log_offset = 0;
        ui.screen = SCR_LOGS;
    } else if (m->param_count == 0) {
        start_run();
    } else {
        ui.screen = SCR_PARAMS;
    }
}

static bool handle_menu(int ch)
{
    if (ch == KEY_UP || ch == 'k')
        ui.sel_module = (ui.sel_module + ui.nmods - 1) % ui.nmods;
    else if (ch == KEY_DOWN || ch == 'j')
        ui.sel_module = (ui.sel_module + 1) % ui.nmods;
    else if (ch == KEY_HOME)
        ui.sel_module = 0;
    else if (ch == KEY_END)
        ui.sel_module = ui.nmods - 1;
    else if (ch >= '1' && ch <= '9')
        ui.sel_module = TS_MIN(ch - '1', ui.nmods - 1);
    else if (ch == '0')
        ui.sel_module = TS_MIN(9, ui.nmods - 1);
    else if (is_enter(ch) || ch == KEY_RIGHT)
        open_module();
    else if (ch == '?') {
        ui.help_return = SCR_MENU;
        ui.screen = SCR_HELP;
    } else if (ch == 'q' || ch == 'Q')
        return false;
    return true;
}

/* ---------------- screen: parameters ---------------- */

static const char *choice_label(const char *value)
{
    static const struct { const char *key, *label; } choices[] = {
        { "yes", "Có" }, { "no", "Không" }, { "sum", "Tính tổng" },
        { "prime", "Số nguyên tố" }, { "primes", "Đếm nguyên tố" }, { "blocks", "Khối dữ liệu" },
        { "static", "Chia trước" }, { "dynamic", "Cấp việc động" }, { "counter", "Bộ đếm" },
        { "inventory", "Tồn kho" }, { "bank", "Số dư" }, { "compare", "So sánh" },
        { "loadstore", "Đọc rồi ghi" }, { "atomic", "Nguyên tử" }, { "unsafe", "Không an toàn" },
        { "mutex", "Khóa mutex" }, { "lock", "Chờ khóa" }, { "trylock", "Thử khóa" },
        { "none", "Không khóa" }, { "condvar", "Biến điều kiện" }, { "rwlock", "Khóa đọc/ghi" },
        { "detect", "Phát hiện" }, { "ordering", "Theo thứ tự" }, { "timeout", "Giới hạn chờ" },
        { "process", "Tiến trình riêng" }, { "checksum", "Mã kiểm" }, { "mixed", "Hỗn hợp" },
        { "quick", "Nhanh" }, { "full", "Đầy đủ" }, { "all", "Tất cả" }, { "compute", "Tính toán" },
        { "sync", "Đồng bộ" }, { "pool", "Nhóm luồng" }, { "prodcons", "Tạo và nhận" },
        { "debug", "Gỡ lỗi" }, { "info", "Thông tin" }, { "warn", "Cảnh báo" }, { "error", "Lỗi" }
    };
    for (size_t i = 0; i < TS_ARRAY_LEN(choices); ++i)
        if (strcmp(value, choices[i].key) == 0)
            return choices[i].label;
    return value;
}

static void draw_params(void)
{
    const ts_module_t *m = current_module();
    char title[96];
    snprintf(title, sizeof title, "%d. %s - tham số", m->number, m->title);
    header(title, NULL);
    int y = 2;
    for (const char *const *d = m->description; d != NULL && *d != NULL; d++)
        put(y++, 2, color(CP_NOTE), "%s", *d);
    y++;
    ts_param_values_t *v = &ui.values[ui.sel_module];
    for (int i = 0; i < m->param_count; i++) {
        const ts_param_def_t *p = &m->params[i];
        char val[64], range[64];
        modules_format_value(m, i, v, val, sizeof val);
        if (p->kind == TS_PARAM_INT)
            snprintf(range, sizeof range, "%ld..%ld", p->min, p->max);
        else if (p->kind == TS_PARAM_BOOL)
            snprintf(range, sizeof range, "có/không");
        else
            snprintf(range, sizeof range, "%d lựa chọn", p->choice_count);
        bool sel = i == ui.sel_param;
        int a = sel ? (g_colors ? color(CP_SELECT) : TA_REVERSE) : 0;
        put(y + i, 2, a, " %s", p->label);
        if (sel && ui.editing) {
            put(y + i, 38, a, "[%s_]", ui.input);
        } else {
            const char *display = p->kind == TS_PARAM_INT ? val : choice_label(val);
            put(y + i, 38, a, "< %s >", display);
            put(y + i, 58, a, "%s", range);
        }
    }
    const ts_param_def_t *p = &m->params[ui.sel_param];
    int hy = y + m->param_count + 1;
    if (p->help != NULL && p->help[0] != '\0')
        put(hy, 2, color(CP_NOTE), "%s", p->help);
    if (p->kind == TS_PARAM_CHOICE) {
        char list[200] = "";
        for (int c = 0; c < p->choice_count; c++) {
            strncat(list, p->choices[c], sizeof list - strlen(list) - 1);
            if (c + 1 < p->choice_count)
                strncat(list, " | ", sizeof list - strlen(list) - 1);
        }
        put(hy + 1, 2, 0, "Giá trị khi nhập bằng bàn phím: %s", list);
    }
    put(hy + 2, 2, 0, "Lệnh CLI: threadsync run %s ...", m->key);
    draw_flash(LINES - 2);
    if (ui.editing)
        footer("Nhập giá trị  Enter xác nhận  Esc hủy");
    else
        footer(m->kind == TS_MODULE_TASK_SYSTEM
                   ? "↑/↓ chọn  ←/→ đổi  Enter nhập  r bắt đầu  d mặc định  q trở về"
                   : "↑/↓ chọn  ←/→ đổi  Enter nhập  r chạy  d mặc định  q trở về");
}

static void start_task_system(void);

static void adjust_param(int dir)
{
    const ts_module_t *m = current_module();
    const ts_param_def_t *p = &m->params[ui.sel_param];
    long *v = &ui.values[ui.sel_module].v[ui.sel_param];
    if (p->kind == TS_PARAM_CHOICE || p->kind == TS_PARAM_BOOL) {
        long n = p->max - p->min + 1;
        *v = p->min + ((*v - p->min + dir) % n + n) % n; /* cycle */
        return;
    }
    long step = p->step > 0 ? p->step : 1;
    long nv = *v + dir * step;
    if (nv < p->min) nv = p->min;
    if (nv > p->max) nv = p->max;
    *v = nv;
}

static void handle_params(int ch)
{
    const ts_module_t *m = current_module();
    if (ui.editing) {
        if (is_enter(ch)) {
            char err[200];
            if (ui.input_len > 0 &&
                modules_set_value_text(m, ui.sel_param, ui.input, &ui.values[ui.sel_module], err,
                                       sizeof err) != 0)
                ui_flash("%s", err);
            ui.editing = false;
        } else if (ch == 27) {
            ui.editing = false;
        } else if (is_backspace(ch)) {
            if (ui.input_len > 0)
                ui.input[--ui.input_len] = '\0';
        } else if (ch >= 32 && ch < 127 && ui.input_len < (int)sizeof ui.input - 1) {
            ui.input[ui.input_len++] = (char)ch;
            ui.input[ui.input_len] = '\0';
        }
        return;
    }
    if (ch == KEY_UP || ch == 'k')
        ui.sel_param = (ui.sel_param + m->param_count - 1) % m->param_count;
    else if (ch == KEY_DOWN || ch == 'j')
        ui.sel_param = (ui.sel_param + 1) % m->param_count;
    else if (ch == KEY_LEFT || ch == 'h' || ch == '-')
        adjust_param(-1);
    else if (ch == KEY_RIGHT || ch == 'l' || ch == '+')
        adjust_param(+1);
    else if (is_enter(ch)) {
        ui.editing = true;
        ui.input[0] = '\0';
        ui.input_len = 0;
    } else if (ch == 'd' || ch == 'D') {
        modules_default_values(m, &ui.values[ui.sel_module]);
        ui_flash("Đã khôi phục mặc định");
    } else if (ch == 'r' || ch == 'R' || ch == KEY_F(5)) {
        if (m->kind == TS_MODULE_TASK_SYSTEM)
            start_task_system();
        else
            start_run();
    } else if (ch == '?') {
        ui.help_return = SCR_PARAMS;
        ui.screen = SCR_HELP;
    } else if (is_back(ch) || ch == KEY_BACKSPACE) {
        ui.screen = SCR_MENU;
    }
}

/* ---------------- screen: live visualization ---------------- */

static void draw_logs_box(int y0, int rows, ts_log_level_t min)
{
    if (rows <= 1)
        return;
    put(y0, 0, color(CP_TITLE) | TA_BOLD, "-- Nhật ký gần đây (%s+) ", logger_level_name(min));
    size_t n = logger_snapshot(g_logs, (size_t)(rows - 1), min);
    for (size_t i = 0; i < n; i++) {
        const ts_log_entry_t *e = &g_logs[i];
        int a = e->level == TS_LOG_ERROR ? color(CP_BAD)
              : e->level == TS_LOG_WARN  ? color(CP_WARN)
              : e->level == TS_LOG_DEBUG ? TA_DIM : 0;
        put(y0 + 1 + (int)i, 0, a, "%s %-5s %-12.12s %-9.9s %s", e->time_text,
            logger_level_name(e->level), e->thread, e->module, e->message);
    }
}

static void draw_cells(int y, const ts_monitor_snapshot_t *s)
{
    put(y, 0, color(CP_TITLE) | TA_BOLD, "-- %s (H = vị trí đọc tiếp, T = vị trí ghi tiếp)", s->cells_label);
    int per_line = (COLS - 2) / 5;
    int shown = TS_MIN(s->cell_count, per_line);
    char line[512] = "", marks[512] = "";
    for (int i = 0; i < shown; i++) {
        char cell[8];
        if (s->cells[i] < 0)
            snprintf(cell, sizeof cell, "[   ]");
        else
            snprintf(cell, sizeof cell, "[%3ld]", s->cells[i] % 1000);
        strcat(line, cell);
        char m[6] = "     ";
        if (i == s->cell_head) m[1] = 'H';
        if (i == s->cell_tail) m[3] = 'T';
        strcat(marks, m);
    }
    put(y + 1, 1, color(CP_RUNNING), "%s", line);
    put(y + 2, 1, color(CP_WARN), "%s", marks);
    if (s->cell_count > shown)
        put(y + 1, COLS - 10, TA_DIM, "+%d mục khác", s->cell_count - shown);
}

static void draw_run(void)
{
    ts_monitor_snapshot_t *s = &g_snap;
    monitor_snapshot(s);
    const ts_module_t *m = ui.run.module ? ui.run.module : current_module();
    char title[96], right[64], el[24];
    uint64_t end = ui.running ? ts_now_ns() : ui.run_end_ns;
    ts_format_duration(end - ui.run_start_ns, el, sizeof el);
    snprintf(title, sizeof title, "%d. %s", m->number, m->title);
    snprintf(right, sizeof right, "%s  %s", ui.running ? "ĐANG CHẠY" : "ĐÃ XONG", el);
    header(title, right);

    put(1, 1, TA_BOLD, "Trạng thái: %s", s->status);
    if (s->progress_total > 0) {
        double f = (double)s->progress_done / (double)s->progress_total;
        put(2, 1, 0, "Tiến độ %llu/%llu", (unsigned long long)s->progress_done,
            (unsigned long long)s->progress_total);
        bar(2, 30, COLS - 32, f, color(CP_BAR));
    }

    /* layout: threads table, then gauges, cells, notes, then log box */
    int log_rows = LINES >= 32 ? 7 : 5;
    int bottom = LINES - 2 - log_rows;           /* last row usable by the middle area */
    int extra = s->gauge_count + (s->cell_count > 0 ? 3 : 0) + s->note_count +
                (s->gauge_count + s->note_count > 0 ? 1 : 0);
    int y = 4;
    int thread_rows = bottom - y - extra;
    if (thread_rows < 4)
        thread_rows = 4;
    put(3, 0, TA_BOLD | TA_UNDERLINE, "%-3s %-14s %-9s %-9s %8s %9s  %-s", "ID", "LUỒNG", "VAI TRÒ",
        "TRẠNG THÁI", "LƯỢT", "CHỜ ms", "CHI TIẾT");
    int shown = TS_MIN(s->thread_count, thread_rows);
    for (int i = 0; i < shown; i++) {
        const ts_thread_info_t *t = &s->threads[i];
        put(y + i, 0, 0, "%-3d %s", t->id, t->name);
        put(y + i, 19, 0, "%s", t->role);
        put(y + i, 29, state_attr(t->state), "%-9s", monitor_state_name(t->state));
        put(y + i, 39, 0, "%8llu %9.1f  %s", (unsigned long long)t->ops, ts_ns_to_ms(t->wait_ns),
            t->detail);
    }
    if (s->thread_count > shown)
        put(y + shown, 0, TA_DIM, "... còn %d luồng", s->thread_count - shown);
    y += shown + (s->thread_count > shown ? 1 : 0) + 1;

    for (int g = 0; g < s->gauge_count && y < bottom; g++, y++) {
        const ts_gauge_t *gg = &s->gauges[g];
        put(y, 0, 0, "%s", gg->label);
        put(y, 26, 0, "%6ld / %-6ld", gg->value, gg->max);
        if (gg->max > 0)
            bar(y, 42, COLS - 44, (double)gg->value / (double)gg->max, color(CP_BAR));
    }
    if (s->cell_count > 0 && y + 2 < bottom + 1) {
        draw_cells(y, s);
        y += 3;
    }
    for (int n = 0; n < s->note_count && y <= bottom; n++, y++)
        put(y, 0, color(CP_NOTE), "%s", s->notes[n]);

    draw_logs_box(LINES - 1 - log_rows, log_rows, TS_LOG_INFO);
    draw_flash(LINES - 2);
    if (ui.running)
        footer("c dừng an toàn (chương trình đang chạy)");
    else
        footer(ui.run.rc == 0 ? "Enter xem kết quả  r chạy lại  q trở về  [đạt]"
               : ui.run.rc == 1 ? "Enter xem kết quả  r chạy lại  q trở về  [kiểm tra thất bại]"
                                : "Enter xem kết quả  r chạy lại  q trở về  [có lỗi]");
}

static void handle_run(int ch)
{
    if (ui.running) {
        if (ch == 'c' || ch == 'C') {
            ts_request_cancel();
            ui_flash("Đã yêu cầu hủy, các luồng sẽ dừng ở điểm kiểm tra kế tiếp");
        }
        return;
    }
    if (is_enter(ch) || ch == 'v') {
        ui.report_top = 0;
        ui.screen = SCR_REPORT;
    } else if (ch == 'r' || ch == 'R') {
        start_run();
    } else if (is_back(ch)) {
        ui.screen = current_module()->param_count > 0 ? SCR_PARAMS : SCR_MENU;
    }
}

/* ---------------- screen: report ---------------- */

static void format_report_line(const ts_report_line_t *l, char *buf, size_t len, int *attr)
{
    *attr = 0;
    switch (l->style) {
    case RPT_HEADER:
        snprintf(buf, len, "== %s ==", l->text);
        *attr = color(CP_TITLE) | TA_BOLD;
        break;
    case RPT_KV:
        snprintf(buf, len, "  %-34s %s", l->key, l->text);
        break;
    case RPT_GOOD:
        snprintf(buf, len, "  [ĐẠT] %s", l->text);
        *attr = color(CP_GOOD) | TA_BOLD;
        break;
    case RPT_BAD:
        snprintf(buf, len, "  [LỖI] %s", l->text);
        *attr = color(CP_BAD) | TA_BOLD;
        break;
    case RPT_WARN:
        snprintf(buf, len, "  [LƯU Ý] %s", l->text);
        *attr = color(CP_WARN) | TA_BOLD;
        break;
    case RPT_NOTE:
        snprintf(buf, len, "  * %s", l->text);
        *attr = color(CP_NOTE);
        break;
    case RPT_TABLE_HEAD:
        snprintf(buf, len, "  %s", l->text);
        *attr = TA_BOLD | TA_UNDERLINE;
        break;
    case RPT_TABLE_ROW:
        snprintf(buf, len, "  %s", l->text);
        break;
    case RPT_BLANK:
        buf[0] = '\0';
        break;
    default:
        snprintf(buf, len, "  %s", l->text);
        break;
    }
}

static void draw_report(void)
{
    const ts_report_t *r = ui.run.report;
    char right[64];
    snprintf(right, sizeof right, "Kiểm tra: %d đạt, %d lỗi", r->checks_passed,
             r->checks_failed);
    header(r->title, right);
    int rows = LINES - 3;
    int max_top = r->count > rows ? r->count - rows : 0;
    if (ui.report_top > max_top) ui.report_top = max_top;
    if (ui.report_top < 0) ui.report_top = 0;
    for (int i = 0; i < rows && ui.report_top + i < r->count; i++) {
        char buf[300];
        int a;
        format_report_line(&r->lines[ui.report_top + i], buf, sizeof buf, &a);
        put(1 + i, 0, a, "%s", buf);
    }
    if (r->truncated)
        put(LINES - 2, 1, color(CP_WARN), "(báo cáo giới hạn ở %d dòng)", TS_REPORT_MAX_LINES);
    draw_flash(LINES - 2);
    char keys[128];
    snprintf(keys, sizeof keys, "↑/↓ hoặc PgUp/PgDn cuộn  s lưu  r chạy lại  q trở về   dòng %d/%d", TS_MIN(ui.report_top + 1, r->count), r->count);
    footer(keys);
}

static void save_report(void)
{
    char stamp[32], path[256];
    ts_ensure_dir(TS_RESULTS_DIR);
    ts_timestamp_for_file(stamp, sizeof stamp);
    snprintf(path, sizeof path, "%s/report_%s_%s.txt", TS_RESULTS_DIR,
             ui.run.module ? ui.run.module->key : "module", stamp);
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        char eb[96];
        ui_flash("Không ghi được %s: %s", path, ts_strerror(errno, eb, sizeof eb));
        return;
    }
    report_print(ui.run.report, fp);
    fclose(fp);
    ui_flash("Đã lưu báo cáo tại %s", path);
    LOG_INFO(MOD, "Đã lưu báo cáo tại %s", path);
}

static void handle_report(int ch)
{
    int page = LINES - 4;
    if (ch == KEY_UP || ch == 'k') ui.report_top--;
    else if (ch == KEY_DOWN || ch == 'j') ui.report_top++;
    else if (ch == KEY_PPAGE) ui.report_top -= page;
    else if (ch == KEY_NPAGE || ch == ' ') ui.report_top += page;
    else if (ch == KEY_HOME || ch == 'g') ui.report_top = 0;
    else if (ch == KEY_END || ch == 'G') ui.report_top = TS_REPORT_MAX_LINES;
    else if (ch == 's' || ch == 'S') save_report();
    else if (ch == 'r' || ch == 'R') start_run();
    else if (is_back(ch)) ui.screen = SCR_RUN;
}

/* ---------------- screen: logs (module 14) ---------------- */

static void draw_logs(void)
{
    static const char *const LV[] = { "DEBUG", "INFO", "WARN", "ERROR" };
    char right[96];
    snprintf(right, sizeof right, "Mức >= %s   tệp: %s", LV[ui.log_level],
             logger_file_path() ? logger_file_path() : "(trống)");
    header("14. Theo dõi nhật ký", right);
    int rows = LINES - 3;
    size_t n = logger_snapshot(g_logs, TS_LOG_RING_CAPACITY, (ts_log_level_t)ui.log_level);
    int max_off = (int)n > rows ? (int)n - rows : 0;
    if (ui.log_offset > max_off) ui.log_offset = max_off;
    if (ui.log_offset < 0) ui.log_offset = 0;
    int first = (int)n - rows - ui.log_offset;
    if (first < 0) first = 0;
    for (int i = 0; i < rows && first + i < (int)n; i++) {
        const ts_log_entry_t *e = &g_logs[first + i];
        int a = e->level == TS_LOG_ERROR ? color(CP_BAD) | TA_BOLD
              : e->level == TS_LOG_WARN  ? color(CP_WARN)
              : e->level == TS_LOG_DEBUG ? TA_DIM : 0;
        put(1 + i, 0, a, "#%-6llu %s %-5s %-12.12s %-10.10s %s", (unsigned long long)e->seq,
            e->time_text, logger_level_name(e->level), e->thread, e->module, e->message);
    }
    if (n == 0)
        put(2, 2, TA_DIM, "(chưa có mục nhật ký ở mức này)");
    draw_flash(LINES - 2);
    footer(ui.log_offset == 0 ? "1 gỡ lỗi  2 thông tin  3 cảnh báo  4 lỗi  ↑/PgUp cuộn  q trở về  [đang theo dõi]"
                              : "1 gỡ lỗi  2 thông tin  3 cảnh báo  4 lỗi  ↓/End theo dõi  q trở về");
}

static void handle_logs(int ch)
{
    int page = LINES - 4;
    if (ch >= '1' && ch <= '4') { ui.log_level = ch - '1'; ui.log_offset = 0; }
    else if (ch == KEY_UP || ch == 'k') ui.log_offset++;
    else if (ch == KEY_DOWN || ch == 'j') ui.log_offset--;
    else if (ch == KEY_PPAGE) ui.log_offset += page;
    else if (ch == KEY_NPAGE || ch == ' ') ui.log_offset -= page;
    else if (ch == KEY_END || ch == 'f') ui.log_offset = 0;
    else if (ch == KEY_HOME) ui.log_offset = TS_LOG_RING_CAPACITY;
    else if (is_back(ch)) ui.screen = SCR_MENU;
}

/* ---------------- screen: task system dashboard (module 11) ---------------- */

static void msg_out(void *ctx, const char *line)
{
    TS_UNUSED(ctx);
    if (ui.msg_count == (int)TS_ARRAY_LEN(ui.msgs)) {
        memmove(ui.msgs[0], ui.msgs[1], sizeof ui.msgs[0] * (TS_ARRAY_LEN(ui.msgs) - 1));
        ui.msg_count--;
    }
    ts_strlcpy(ui.msgs[ui.msg_count++], line, sizeof ui.msgs[0]);
}

static void start_task_system(void)
{
    const ts_param_values_t *v = &ui.values[ui.sel_module];
    taskmgr_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (size_t)v->v[3] };
    monitor_reset("Hệ thống xử lý tác vụ đồng thời");
    ts_clear_cancel();
    int rc = taskmgr_create(&ui.tm, &cfg);
    if (rc != 0) {
        ui_flash("Không khởi động được hệ thống tác vụ (lỗi %d)", rc);
        ui.tm = NULL;
        return;
    }
    ui.msg_count = 0;
    ui.cmd_mode = false;
    msg_out(NULL, "Hệ thống đã chạy. b gửi loạt, p số nguyên tố, t văn bản, f tệp, k mã kiểm, : nhập lệnh");
    ui.screen = SCR_TASKS;
}

static void stop_task_system(void)
{
    if (ui.tm == NULL)
        return;
    erase();
    header("11. Hệ thống xử lý tác vụ đồng thời", "Đang dừng");
    put(2, 2, TA_BOLD, "Đang hủy tác vụ chưa chạy và chờ các tác vụ còn lại hoàn tất...");
    refresh();
    tshell_execute(ui.tm, "cancel all", msg_out, NULL);
    taskmgr_destroy(ui.tm); /* drains, joins the dispatcher and every worker */
    ui.tm = NULL;
    ui.screen = SCR_PARAMS;
    ui_flash("Hệ thống tác vụ đã dừng an toàn");
}

static void draw_tasks(void)
{
    taskmgr_stats_t st;
    ts_pool_snapshot_t snap;
    taskmgr_get_stats(ui.tm, &st);
    taskmgr_pool_snapshot(ui.tm, &snap);
    char up[24], right[64];
    ts_format_duration(st.uptime_ns, up, sizeof up);
    snprintf(right, sizeof right, "%s  thời gian chạy %s", st.accepting ? "ĐANG NHẬN" : "ĐANG DỪNG", up);
    header("11. Hệ thống xử lý tác vụ đồng thời", right);

    put(1, 1, TA_BOLD, "Đã gửi %-6llu Chờ %-5llu Trong hàng %-5llu Đang chạy %-4llu",
        (unsigned long long)st.submitted, (unsigned long long)st.pending,
        (unsigned long long)st.queued, (unsigned long long)st.running);
    put(2, 1, 0, "Hoàn tất ");
    put(2, 11, color(CP_GOOD) | TA_BOLD, "%-6llu", (unsigned long long)st.completed);
    put(2, 18, 0, "Thất bại ");
    put(2, 25, color(CP_BAD) | TA_BOLD, "%-5llu", (unsigned long long)st.failed);
    put(2, 31, 0, "Đã hủy ");
    put(2, 41, color(CP_WARN), "%-5llu", (unsigned long long)st.cancelled);
    put(2, 48, 0, "Thông lượng %.1f tác vụ/s", st.throughput);
    put(3, 1, 0, "Chờ TB %.2f ms  Xử lý TB %.2f ms  I/O %d/%d (đỉnh %d)  Vi phạm thứ tự khóa %ld", st.avg_wait_ms, st.avg_exec_ms, st.io_active, st.io_limit,
        st.io_max_observed, st.lock_order_violations);

    /* bounded queue of the pool */
    put(4, 0, color(CP_TITLE) | TA_BOLD, "-- Hàng đợi %zu/%zu (đỉnh %zu, bộ điều phối chờ %llu lần)", snap.queue.count, snap.queue.capacity,
        snap.queue.high_water, (unsigned long long)snap.queue.producer_waits);
    char line[512] = "";
    int per_line = (COLS - 2) / 6;
    int cells = (int)TS_MIN(snap.queue.capacity, (size_t)per_line);
    if (cells > TS_MONITOR_MAX_CELLS)
        cells = TS_MONITOR_MAX_CELLS; /* keeps `line` within its 512 bytes */
    for (int i = 0; i < cells; i++) {
        char c[12];
        if (i < snap.queue.peek_count)
            snprintf(c, sizeof c, "[%4llu]", (unsigned long long)(snap.queue.peek_tags[i] % 10000));
        else
            snprintf(c, sizeof c, "[    ]");
        strcat(line, c);
    }
    put(5, 1, color(CP_RUNNING), "%s", line);

    /* workers */
    int y = 6;
    put(y++, 0, color(CP_TITLE) | TA_BOLD, "-- Luồng xử lý (%d bận trên %d)", snap.busy, snap.workers);
    int avail = LINES - 2 - 6 - y; /* keep room for tasks + messages */
    int wshow = TS_MIN(snap.workers, TS_MAX(2, avail / 2));
    int per_row = COLS >= 120 ? 2 : 1;
    for (int i = 0; i < wshow * per_row && i < snap.workers; i++) {
        const ts_pool_worker_stats_t *w = &snap.worker[i];
        int col = (i % per_row) * (COLS / per_row);
        int row = y + i / per_row;
        int a = w->state == POOL_WORKER_BUSY ? color(CP_RUNNING) | TA_BOLD
              : w->state == POOL_WORKER_IDLE ? color(CP_WAITING) : color(CP_FINISHED);
        char cur[24] = "";
        if (w->state == POOL_WORKER_BUSY)
            snprintf(cur, sizeof cur, "Tác vụ #%llu", (unsigned long long)w->current_tag);
        double util = snap.uptime_ns ? 100.0 * (double)w->busy_ns / (double)snap.uptime_ns : 0;
        put(row, col, 0, "Luồng-%02d ", i + 1);
        put(row, col + 10, a, "%-8s", pool_worker_state_name(w->state));
        put(row, col + 19, 0, "%-12s xong %-5llu lỗi %-3llu bận %4.1f%%", cur,
            (unsigned long long)w->tasks_done, (unsigned long long)w->tasks_failed, util);
    }
    int wrows = (TS_MIN(wshow * per_row, snap.workers) + per_row - 1) / per_row;
    if (snap.workers > wshow * per_row)
        put(y + wrows, 0, TA_DIM, "... còn %d luồng", snap.workers - wshow * per_row);
    y += wrows + (snap.workers > wshow * per_row ? 1 : 0);

    /* recent tasks */
    int msg_rows = 4;
    int task_rows = LINES - 2 - msg_rows - y - 1;
    put(y++, 0, color(CP_TITLE) | TA_BOLD, "-- Tác vụ gần đây (mới nhất trước)");
    if (task_rows > 0) {
        ts_task_record_t recs[64];
        size_t n = taskmgr_list(ui.tm, recs, (size_t)TS_MIN(task_rows, 64), 0, true, -1);
        for (size_t i = 0; i < n; i++) {
            const ts_task_record_t *r = &recs[i];
            int a = r->status == TASK_COMPLETED ? color(CP_GOOD)
                  : r->status == TASK_FAILED    ? color(CP_BAD) | TA_BOLD
                  : r->status == TASK_RUNNING   ? color(CP_RUNNING) | TA_BOLD
                  : r->status == TASK_CANCELLED ? color(CP_WARN) : 0;
            char ex[24] = "";
            if (r->status == TASK_COMPLETED || r->status == TASK_FAILED)
                ts_format_duration(r->exec_ns, ex, sizeof ex);
            put(y + (int)i, 0, 0, "#%-5llu %-8s", (unsigned long long)r->id,
                taskmgr_type_name(r->type));
            put(y + (int)i, 16, a, "%-10s", taskmgr_status_name(r->status));
            put(y + (int)i, 27, 0, "W%-3d %-9s %s", r->worker_id, ex,
                r->error[0] ? r->error : r->result_text);
        }
    }

    /* shell output */
    int my = LINES - 1 - msg_rows;
    for (int i = 0; i < msg_rows; i++) {
        int idx = ui.msg_count - msg_rows + i;
        if (idx >= 0)
            put(my + i, 0, TA_DIM, "%s", ui.msgs[idx]);
    }
    if (ui.cmd_mode) {
        fill_line(LINES - 1, 0);
        put(LINES - 1, 0, TA_BOLD, "tasks> %s_", ui.input);
    } else {
        draw_flash(LINES - 2);
        footer("b gửi loạt  p nguyên tố  t văn bản  f tệp  k mã kiểm  x hủy  : lệnh  q dừng");
    }
}

static void submit_quick(ts_task_type_t type)
{
    static uint64_t counter = 0;
    char cmd[128];
    counter++;
    switch (type) {
    case TASK_PRIME:
        snprintf(cmd, sizeof cmd, "submit prime %llu %llu",
                 (unsigned long long)(counter * 100000ULL),
                 (unsigned long long)(counter * 100000ULL + 400000ULL));
        break;
    case TASK_TEXT:
        snprintf(cmd, sizeof cmd, "submit text \"Các luồng chia sẻ bộ nhớ của tiến trình (%llu)\"", (unsigned long long)counter);
        break;
    case TASK_FILE_STATS:
        snprintf(cmd, sizeof cmd, "submit file data/sample.txt");
        break;
    default:
        snprintf(cmd, sizeof cmd, "submit checksum data/sample.txt");
        break;
    }
    tshell_execute(ui.tm, cmd, msg_out, NULL);
}

static void handle_tasks(int ch)
{
    if (ui.cmd_mode) {
        if (is_enter(ch)) {
            ui.cmd_mode = false;
            char first[16] = "";
            sscanf(ui.input, "%15s", first);
            if (ts_str_ieq(first, "wait") || ts_str_ieq(first, "sleep")) {
                msg_out(NULL, "Lệnh wait/sleep làm giao diện ngừng cập nhật. Hãy theo dõi tiến độ trên màn hình hoặc dùng lệnh này trong CLI.");
            } else if (ts_str_ieq(first, "quit") || ts_str_ieq(first, "exit")) {
                stop_task_system();
            } else if (ui.input_len > 0) {
                char echo[200];
                snprintf(echo, sizeof echo, "> %s", ui.input);
                msg_out(NULL, echo);
                tshell_execute(ui.tm, ui.input, msg_out, NULL);
            }
        } else if (ch == 27) {
            ui.cmd_mode = false;
        } else if (is_backspace(ch)) {
            if (ui.input_len > 0)
                ui.input[--ui.input_len] = '\0';
        } else if (ch >= 32 && ch < 127 && ui.input_len < (int)sizeof ui.input - 1) {
            ui.input[ui.input_len++] = (char)ch;
            ui.input[ui.input_len] = '\0';
        }
        return;
    }
    char cmd[64];
    switch (ch) {
    case ':':
    case '/':
        ui.cmd_mode = true;
        ui.input[0] = '\0';
        ui.input_len = 0;
        break;
    case 'b':
    case 'B':
        snprintf(cmd, sizeof cmd, "batch %ld mixed", ui.values[ui.sel_module].v[4]);
        tshell_execute(ui.tm, cmd, msg_out, NULL);
        break;
    case 'p': submit_quick(TASK_PRIME); break;
    case 't': submit_quick(TASK_TEXT); break;
    case 'f': submit_quick(TASK_FILE_STATS); break;
    case 'k': submit_quick(TASK_CHECKSUM); break;
    case 'x':
    case 'X':
        tshell_execute(ui.tm, "cancel all", msg_out, NULL);
        break;
    case '?':
        ui.help_return = SCR_TASKS;
        ui.screen = SCR_HELP;
        break;
    case 'q':
    case 'Q':
        stop_task_system();
        break;
    default:
        break;
    }
}

/* ---------------- screen: help ---------------- */

static void draw_help(void)
{
    static const char *const L[] = {
        "Điều hướng",
        "  ↑/↓ (k/j) di chuyển   Enter mở hoặc chọn   q hoặc Esc trở về",
        "  ←/→ (h/l) đổi giá trị   d khôi phục mặc định   r hoặc F5 chạy",
        "",
        "Trạng thái luồng",
        "  Đang chạy: xử lý công việc. Đang chờ: đợi khóa, semaphore hoặc biến điều kiện.",
        "  Giữ khóa: ở vùng tới hạn. Đang ngủ: tạm nghỉ.",
        "  Đã xong: kết thúc. Đã thu hồi: đã join. Đã dừng: bị ngắt.",
        "  c yêu cầu dừng mô-đun an toàn",
        "",
        "Báo cáo: ↑/↓ hoặc PgUp/PgDn cuộn, s lưu, r chạy lại",
        "Nhật ký: 1-4 chọn mức, ↑/PgUp cuộn, End theo dõi mới nhất",
        "Tác vụ: b gửi loạt, p/t/f/k gửi tác vụ, x hủy, : nhập lệnh, q dừng",
    };
    header("Trợ giúp", "Nhấn phím bất kỳ");
    for (size_t i = 0; i < TS_ARRAY_LEN(L) && (int)i + 2 < LINES - 1; i++)
        put((int)i + 2, 2, L[i][0] != ' ' && L[i][0] != '\0' ? color(CP_TITLE) | TA_BOLD : 0,
            "%s", L[i]);
    footer("Nhấn phím bất kỳ để trở về");
}

/* ---------------- main loop ---------------- */

int tui_run(void)
{
    SCREEN *scr = newterm(NULL, stdout, stdin); /* unlike initscr, returns NULL on error */
    if (scr == NULL)
        return -1;
    set_term(scr);
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    timeout(TS_TUI_REFRESH_MS);
    curs_set(0);
    init_colors();

    memset(&ui, 0, sizeof ui);
    ui.mods = modules_all(&ui.nmods);
    for (int i = 0; i < ui.nmods && i < (int)TS_ARRAY_LEN(ui.values); i++)
        modules_default_values(&ui.mods[i], &ui.values[i]);
    ui.log_level = TS_LOG_INFO;
    ui.screen = SCR_MENU;
    LOG_INFO(MOD, "Đã mở giao diện (%dx%d, màu %s)", COLS, LINES, g_colors ? "on" : "off");

    bool quit = false;
    while (!quit) {
        if (runtime_interrupted())
            break;
        poll_run();
        if (!too_small()) {
            erase();
            switch (ui.screen) {
            case SCR_MENU:   draw_menu(); break;
            case SCR_PARAMS: draw_params(); break;
            case SCR_RUN:    draw_run(); break;
            case SCR_REPORT: draw_report(); break;
            case SCR_LOGS:   draw_logs(); break;
            case SCR_TASKS:  if (ui.tm) draw_tasks(); break;
            case SCR_HELP:   draw_help(); break;
            }
            refresh();
        }
        int ch = getch(); /* waits at most TS_TUI_REFRESH_MS */
        if (ch == ERR)
            continue;
#if defined(KEY_RESIZE)
        if (ch == KEY_RESIZE)
            continue;
#endif
        if (LINES < TS_TUI_MIN_ROWS || COLS < TS_TUI_MIN_COLS) {
            if (ch == 'q' || ch == 'Q')
                quit = true;
            continue;
        }
        switch (ui.screen) {
        case SCR_MENU:   quit = !handle_menu(ch); break;
        case SCR_PARAMS: handle_params(ch); break;
        case SCR_RUN:    handle_run(ch); break;
        case SCR_REPORT: handle_report(ch); break;
        case SCR_LOGS:   handle_logs(ch); break;
        case SCR_TASKS:  if (ui.tm) handle_tasks(ch); else ui.screen = SCR_PARAMS; break;
        case SCR_HELP:   ui.screen = ui.help_return; break;
        }
    }

    /* Clean shutdown: stop the module, stop the task system, restore the
     * terminal. All threads are joined before returning. */
    if (ui.running || ui.tm != NULL) {
        erase();
        header("ThreadSync", "Đang thoát");
        put(2, 2, TA_BOLD, "Đang dừng các luồng an toàn...");
        refresh();
    }
    stop_run_blocking();
    if (ui.tm != NULL) {
        tshell_execute(ui.tm, "cancel all", msg_out, NULL);
        taskmgr_destroy(ui.tm);
        ui.tm = NULL;
    }
    free(ui.run.report);
    ui.run.report = NULL;
    endwin();
    delscreen(scr);
    LOG_INFO(MOD, "Đã đóng giao diện");
    return 0;
}

#endif /* TS_NO_CURSES */
