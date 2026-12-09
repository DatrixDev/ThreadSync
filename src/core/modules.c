/*
 * modules.c - Registry of the 14 menu entries. Every front-end (CLI
 * subcommands, CLI numbered menu, curses TUI) uses this single table, so the
 * parameters, their limits and the code that runs a demo are defined once.
 */
#include "modules.h"

#include "benchmark.h"
#include "condition_demo.h"
#include "deadlock.h"
#include "logger.h"
#include "monitor.h"
#include "mutex_demo.h"
#include "parallel_compute.h"
#include "platform.h"
#include "pool_demo.h"
#include "producer_consumer.h"
#include "race_condition.h"
#include "reader_writer.h"
#include "runtime.h"
#include "semaphore_demo.h"
#include "sysinfo.h"
#include "task_manager.h"
#include "task_shell.h"
#include "thread_manager.h"

#include <stdlib.h>

#define MOD "Modules"

/* ---------------- choice lists ---------------- */

static const char *const CH_WORKLOAD[] = { "sum", "primes", "blocks" };
static const char *const CH_SCHEDULE[] = { "static", "dynamic" };
static const char *const CH_SCENARIO[] = { "counter", "inventory", "bank" };
static const char *const CH_RACE_MODE[] = { "compare", "loadstore", "mutex", "atomic", "unsafe" };
static const char *const CH_MTX_MODE[] = { "compare", "lock", "trylock", "none" };
static const char *const CH_PC_SYNC[] = { "condvar", "semaphore" };
static const char *const CH_RW_LOCK[] = { "compare", "rwlock", "mutex" };
static const char *const CH_DL[] = { "detect", "ordering", "trylock", "timeout", "process" };
static const char *const CH_POOL_TYPE[] = { "prime", "sum", "checksum", "mixed" };
static const char *const CH_PRESET[] = { "quick", "full" };
static const char *const CH_SUITES[] = { "all", "compute", "sync", "pool", "prodcons" };
static const char *const CH_LEVEL[] = { "debug", "info", "warn", "error" };

#define P_INT(k, l, mn, mx, d, st, h)  { k, l, TS_PARAM_INT, mn, mx, d, st, NULL, 0, h }
#define P_BOOL(k, l, d, h)             { k, l, TS_PARAM_BOOL, 0, 1, d, 1, NULL, 0, h }
#define P_CHOICE(k, l, ch, d, h) \
    { k, l, TS_PARAM_CHOICE, 0, (long)TS_ARRAY_LEN(ch) - 1, d, 1, ch, (int)TS_ARRAY_LEN(ch), h }

/* ---------------- 1. thread management ---------------- */

static const ts_param_def_t P_THREADS[] = {
    P_INT("threads", "Số luồng", 1, TS_MAX_DEMO_THREADS, 8, 1, "Số luồng xử lý cần tạo"),
    P_INT("iterations", "Công việc mỗi luồng (n)", 1, 50000000, 2000000, 500000,
          "Mỗi luồng tính id * n(n+1)/2"),
    P_INT("delay", "Độ trễ mỗi bước (ms)", 0, 1000, 40, 10, "Khoảng nghỉ để quan sát trạng thái"),
    P_BOOL("detach", "Minh họa luồng tách", 1, "Chạy thêm một luồng tự thu hồi tài nguyên"),
    P_BOOL("process", "So sánh luồng và tiến trình", 1, "Tạo tiến trình con để so sánh bộ nhớ"),
};
static const char *const D_THREADS[] = {
    "Tạo, chờ và tách luồng, xem mã định danh và kết quả.",
    "Các luồng cùng tiến trình chia sẻ bộ nhớ. fork() tạo tiến trình riêng.",
    NULL };

static int run_threads(const ts_param_values_t *v, ts_report_t *rep)
{
    thrmgr_config_t cfg = { (int)v->v[0], v->v[1], (int)v->v[2], v->v[3] != 0, v->v[4] != 0 };
    thrmgr_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = thrmgr_run(&cfg, res);
    if (rc == 0)
        thrmgr_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 2. single vs multi-thread ---------------- */

static const ts_param_def_t P_COMPUTE[] = {
    P_CHOICE("workload", "Loại công việc", CH_WORKLOAD, 1,
             "sum tính tổng, primes đếm số nguyên tố, blocks xử lý các khối dữ liệu"),
    P_INT("size", "Kích thước bài toán", 1000, 50000000, 2000000, 500000,
          "Số phần tử, giới hạn số nguyên tố hoặc số khối (tối đa 256 MB)"),
    P_INT("threads", "Số luồng", 1, TS_MAX_DEMO_THREADS, 4, 1, "Số luồng chạy song song"),
    P_INT("runs", "Số lần chạy", 1, 50, 3, 1, "Số lần đo mỗi cách thực hiện"),
    P_CHOICE("schedule", "Cách chia việc", CH_SCHEDULE, 1,
             "static chia trước công việc, dynamic cấp thêm việc khi luồng rảnh"),
    P_INT("block_kb", "Kích thước khối (KB)", 1, 1024, 64, 16, "Chỉ áp dụng cho công việc blocks"),
};
static const char *const D_COMPUTE[] = {
    "So sánh cùng một bài toán trên một luồng và nhiều luồng.",
    "Kiểm tra kết quả, thời gian, hệ số tăng tốc và hiệu suất.",
    NULL };

static int run_compute(const ts_param_values_t *v, ts_report_t *rep)
{
    pcomp_config_t cfg = { (pcomp_workload_t)v->v[0], v->v[1], (int)v->v[2], (int)v->v[3],
                           (pcomp_schedule_t)v->v[4], (int)v->v[5] };
    pcomp_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pcomp_run(&cfg, res);
    if (rc == 0)
        pcomp_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 3. race condition ---------------- */

static const ts_param_def_t P_RACE[] = {
    P_CHOICE("scenario", "Tình huống", CH_SCENARIO, 0, "counter là bộ đếm, inventory là tồn kho, bank là số dư"),
    P_CHOICE("mode", "Chế độ", CH_RACE_MODE, 0,
             "compare so sánh các chế độ, unsafe minh họa tranh chấp dữ liệu có chủ đích"),
    P_INT("threads", "Số luồng", 2, TS_MAX_DEMO_THREADS, 4, 1, "Số luồng chạy đồng thời"),
    P_INT("iterations", "Số thao tác mỗi luồng", 1, 10000000, 100000, 10000, ""),
    P_INT("yield", "Nhường CPU sau mỗi N thao tác", 0, 1000000, 64, 16,
          "Tăng khả năng tranh chấp (0 để tắt)"),
};
static const char *const D_RACE[] = {
    "Minh họa mất cập nhật và cách dùng mutex hoặc phép toán nguyên tử để đồng bộ.",
    NULL };

static int run_race(const ts_param_values_t *v, ts_report_t *rep)
{
    race_config_t cfg = { (race_scenario_t)v->v[0], (race_mode_t)v->v[1], (int)v->v[2], v->v[3],
                          (int)v->v[4] };
    race_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = race_run(&cfg, res);
    if (rc == 0)
        race_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 4. mutex ---------------- */

static const ts_param_def_t P_MUTEX[] = {
    P_INT("threads", "Số luồng", 1, TS_MAX_DEMO_THREADS, 6, 1, ""),
    P_INT("iterations", "Số lần vào vùng tới hạn", 1, 100000, 40, 10, ""),
    P_INT("hold_us", "Thời gian trong vùng tới hạn (µs)", 0, 200000, 3000, 500, "Công việc khi đang giữ khóa"),
    P_INT("think_us", "Thời gian ngoài vùng tới hạn (µs)", 0, 200000, 2000, 500, "Công việc sau khi nhả khóa"),
    P_CHOICE("mode", "Chế độ", CH_MTX_MODE, 0, "compare lần lượt so sánh không khóa, khóa chờ và thử khóa"),
};
static const char *const D_MUTEX[] = {
    "Minh họa lấy khóa, thử khóa và thời gian giữ khóa.",
    NULL };

static int run_mutex(const ts_param_values_t *v, ts_report_t *rep)
{
    mtx_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                         (mtx_mode_t)v->v[4] };
    mtx_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = mtx_run(&cfg, res);
    if (rc == 0)
        mtx_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 5. semaphore ---------------- */

static const ts_param_def_t P_SEM[] = {
    P_INT("threads", "Số luồng", 1, TS_MAX_DEMO_THREADS, 10, 1, ""),
    P_INT("resources", "Số tài nguyên", 1, TS_MAX_RESOURCES, 3, 1, "Số đơn vị tài nguyên có thể cấp phát"),
    P_INT("rounds", "Số lượt dùng mỗi luồng", 1, 1000, 3, 1, ""),
    P_INT("hold_ms", "Thời gian sử dụng (ms)", 0, 5000, 120, 10, ""),
    P_INT("think_ms", "Khoảng nghỉ giữa các lượt (ms)", 0, 5000, 40, 10, ""),
};
static const char *const D_SEM[] = {
    "Dùng semaphore để giới hạn số luồng cùng sử dụng tài nguyên.",
    NULL };

static int run_sem(const ts_param_values_t *v, ts_report_t *rep)
{
    semdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                             (int)v->v[4] };
    semdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = semdemo_run(&cfg, res);
    if (rc == 0)
        semdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 6. condition variable ---------------- */

static const ts_param_def_t P_CV[] = {
    P_INT("waiters", "Số luồng chờ", 1, 32, 4, 1, ""),
    P_INT("signals", "Số tín hiệu", 1, 1000, 8, 1, "Giai đoạn 1 phát mỗi vé một tín hiệu"),
    P_INT("timeout_ms", "Thời gian chờ (ms)", 10, 10000, 500, 50, "Giai đoạn 3 minh họa chờ có thời hạn"),
    P_INT("false_wakeups", "Số lần đánh thức khi điều kiện sai", 0, 100, 3, 1,
          "Giai đoạn 4 báo hiệu khi điều kiện vẫn sai"),
    P_INT("delay", "Độ trễ mỗi bước (ms)", 0, 1000, 80, 10, "Độ trễ để quan sát"),
};
static const char *const D_CV[] = {
    "Minh họa chờ, báo hiệu, đánh thức và hết thời hạn.",
    NULL };

static int run_cv(const ts_param_values_t *v, ts_report_t *rep)
{
    cvdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                            (int)v->v[4] };
    cvdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = cvdemo_run(&cfg, res);
    if (rc == 0)
        cvdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 7. producer-consumer ---------------- */

static const ts_param_def_t P_PC[] = {
    P_INT("producers", "Số luồng tạo", 1, 32, 3, 1, ""),
    P_INT("consumers", "Số luồng tiêu thụ", 1, 32, 2, 1, ""),
    P_INT("buffer", "Kích thước bộ đệm", 1, 4096, 8, 1, "Sức chứa bộ đệm vòng"),
    P_INT("items", "Số phần tử cần truyền", 1, 5000000, 120, 10, ""),
    P_INT("produce_us", "Thời gian tạo (µs)", 0, 1000000, 20000, 5000, ""),
    P_INT("consume_us", "Thời gian xử lý (µs)", 0, 1000000, 35000, 5000, ""),
    P_CHOICE("sync", "Cơ chế đồng bộ", CH_PC_SYNC, 0,
             "condvar dùng mutex và biến điều kiện, semaphore đếm ô trống và ô đầy"),
};
static const char *const D_PC[] = {
    "Luồng tạo và luồng tiêu thụ trao đổi qua bộ đệm có giới hạn.",
    NULL };

static int run_pc(const ts_param_values_t *v, ts_report_t *rep)
{
    pc_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], v->v[3], (int)v->v[4],
                        (int)v->v[5], (pc_sync_t)v->v[6] };
    pc_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pc_run(&cfg, res);
    if (rc == 0)
        pc_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 8. reader-writer ---------------- */

static const ts_param_def_t P_RW[] = {
    P_INT("readers", "Số luồng đọc", 0, 32, 6, 1, ""),
    P_INT("writers", "Số luồng ghi", 0, 16, 2, 1, ""),
    P_INT("ops", "Số thao tác mỗi luồng", 1, 100000, 25, 5, ""),
    P_INT("read_us", "Thời gian đọc (µs)", 0, 1000000, 20000, 5000, ""),
    P_INT("write_us", "Thời gian ghi (µs)", 0, 1000000, 30000, 5000, ""),
    P_INT("think_us", "Thời gian nghỉ (µs)", 0, 1000000, 10000, 5000, ""),
    P_CHOICE("lock", "Loại khóa", CH_RW_LOCK, 0, "compare so sánh khóa đọc/ghi và mutex"),
};
static const char *const D_RW[] = {
    "So sánh đọc ghi đồng thời với truy cập tuần tự qua mutex.",
    NULL };

static int run_rw(const ts_param_values_t *v, ts_report_t *rep)
{
    rw_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3], (int)v->v[4],
                        (int)v->v[5], (rw_lock_kind_t)v->v[6] };
    rw_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = rw_run(&cfg, res);
    if (rc == 0)
        rw_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 9. deadlock ---------------- */

static const ts_param_def_t P_DL[] = {
    P_CHOICE("strategy", "Chiến lược", CH_DL, 0,
             "detect kiểm tra đồ thị chờ, ordering sắp thứ tự khóa, trylock thử khóa, timeout giới hạn chờ, process cô lập tiến trình"),
    P_INT("threads", "Số luồng", 2, TS_DL_MAX_THREADS, 3, 1, ""),
    P_INT("rounds", "Số vòng mỗi luồng", 1, 100, 3, 1, ""),
    P_INT("hold_ms", "Thời gian giữ khóa (ms)", 0, 2000, 100, 10, ""),
    P_INT("watchdog_ms", "Thời hạn giám sát (ms)", 100, 10000, 2000, 100, "Trong chế độ process, đây là thời gian chờ trước khi dừng tiến trình con"),
    P_INT("timeout_ms", "Giới hạn chờ khóa (ms)", 10, 5000, 150, 10, "Dùng trong chiến lược timeout"),
};
static const char *const D_DL[] = {
    "Phát hiện và ngăn bế tắc bằng nhiều chiến lược.",
    NULL };

static int run_dl(const ts_param_values_t *v, ts_report_t *rep)
{
    dl_config_t cfg = { (dl_strategy_t)v->v[0], (int)v->v[1], (int)v->v[2], (int)v->v[3],
                        (int)v->v[4], (int)v->v[5] };
    dl_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = dl_run(&cfg, res);
    if (rc == 0)
        dl_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 10. thread pool ---------------- */

static const ts_param_def_t P_POOL[] = {
    P_INT("workers", "Số luồng xử lý", 1, TS_POOL_MAX_WORKERS, 4, 1, ""),
    P_INT("queue", "Sức chứa hàng đợi", 1, 4096, 16, 4, ""),
    P_INT("tasks", "Số tác vụ", 1, 100000, 200, 50, ""),
    P_CHOICE("type", "Loại tác vụ", CH_POOL_TYPE, 3, ""),
    P_INT("scale", "Khối lượng mỗi tác vụ", 1, 100, 10, 1, ""),
    P_BOOL("nonblocking", "Gửi không chờ", 0, "Thử lại khi hàng đợi đầy và trả về EAGAIN"),
};
static const char *const D_POOL[] = {
    "Các luồng nhận tác vụ từ hàng đợi có giới hạn.",
    NULL };

static int run_pool(const ts_param_values_t *v, ts_report_t *rep)
{
    pdemo_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (pdemo_task_type_t)v->v[3],
                           (int)v->v[4], v->v[5] != 0 };
    pdemo_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    int rc = pdemo_run(&cfg, res);
    if (rc == 0)
        pdemo_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 11. concurrent task processing system ---------------- */

const ts_param_def_t TS_TASK_SYSTEM_PARAMS[] = {
    P_INT("workers", "Số luồng xử lý", 1, TS_POOL_MAX_WORKERS, 4, 1, ""),
    P_INT("queue", "Sức chứa hàng đợi tác vụ", 1, 4096, 16, 4, ""),
    P_INT("io_limit", "Số tác vụ tệp đồng thời", 1, 64, 2, 1, ""),
    P_INT("max_tasks", "Sức chứa danh sách tác vụ", 1, TS_TASK_ABS_MAX, TS_TASK_DEFAULT_MAX, 1024, ""),
    P_INT("demo_tasks", "Số tác vụ minh họa", 1, 100000, 40, 10,
          "Số tác vụ gửi trong mô phỏng tự động và khi nhấn phím gửi loạt"),
};
const int TS_TASK_SYSTEM_PARAM_COUNT = (int)TS_ARRAY_LEN(TS_TASK_SYSTEM_PARAMS);

static const char *const D_TASKS[] = {
    "Gửi, theo dõi và hủy tác vụ trong hệ thống xử lý đồng thời.",
    NULL };

static void report_out(void *ctx, const char *line)
{
    report_line((ts_report_t *)ctx, RPT_TABLE_ROW, "%s", line);
}

static int run_tasks(const ts_param_values_t *v, ts_report_t *rep)
{
    taskmgr_config_t cfg = { (int)v->v[0], (int)v->v[1], (int)v->v[2], (size_t)v->v[3] };
    long demo = v->v[4];
    if ((size_t)demo + 2 > cfg.max_tasks) {
        report_line(rep, RPT_BAD, "max_tasks phải lớn hơn hoặc bằng demo_tasks + 2");
        return EINVAL;
    }
    taskmgr_t *tm = NULL;
    int rc = taskmgr_create(&tm, &cfg);
    if (rc != 0)
        return rc;
    monitor_set_status("Mô phỏng tự động: %ld tác vụ", demo);
    report_header(rep, "Phiên chạy tệp lệnh");
    char batch[48], cancel1[32], cancel2[32];
    snprintf(batch, sizeof batch, "batch %ld mixed", demo);
    /* ids are deterministic: 1..demo = batch, demo+1 = file, demo+2 = text.
     * The last batch tasks are probably still queued, so they can be
     * cancelled; if a worker already started one, cancel reports EBUSY. */
    snprintf(cancel1, sizeof cancel1, "cancel %ld", demo);
    snprintf(cancel2, sizeof cancel2, "cancel %ld", demo > 1 ? demo - 1 : demo);
    const char *script[] = { batch, "submit file data/does-not-exist.txt",
                             "submit text \"An toàn luồng là thuộc tính của toàn chương trình\"",
                             cancel1, cancel2 };
    uint64_t t0 = ts_now_ns();
    for (size_t i = 0; i < TS_ARRAY_LEN(script) && !ts_cancel_requested(); i++) {
        report_line(rep, RPT_TABLE_ROW, "> %s", script[i]);
        tshell_execute(tm, script[i], report_out, rep);
    }
    taskmgr_wait_all(tm, -1);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    report_line(rep, RPT_TABLE_ROW, "> stats");
    tshell_execute(tm, "stats", report_out, rep);
    report_line(rep, RPT_TABLE_ROW, "> workers");
    tshell_execute(tm, "workers", report_out, rep);
    report_line(rep, RPT_TABLE_ROW, "> list 8");
    tshell_execute(tm, "list 8", report_out, rep);

    taskmgr_stats_t st;
    taskmgr_drain(tm);
    taskmgr_get_stats(tm, &st);
    ts_task_record_t missing;
    bool failed_found = false;
    uint64_t missing_id = st.submitted >= 2 ? st.submitted - 1 : 0; /* the bad file task */
    if (missing_id > 0 && taskmgr_get(tm, missing_id, &missing) == 0)
        failed_found = missing.status == TASK_FAILED || missing.status == TASK_CANCELLED;

    report_header(rep, "Tự kiểm tra");
    report_kv(rep, "Thời gian phiên", "%.1f ms", ms);
    report_check(rep, st.submitted == st.completed + st.failed + st.cancelled,
                 "Mọi tác vụ đều kết thúc (%llu = %llu + %llu + %llu)",
                 (unsigned long long)st.submitted, (unsigned long long)st.completed,
                 (unsigned long long)st.failed, (unsigned long long)st.cancelled);
    report_check(rep, st.pending + st.queued + st.running == 0, "Không còn tác vụ chờ hoặc đang chạy");
    report_check(rep, failed_found, "Tệp thiếu khiến tác vụ thất bại hoặc bị hủy, luồng xử lý vẫn hoạt động");
    report_check(rep, st.io_max_observed <= st.io_limit,
                 "Semaphore giới hạn tối đa %d tác vụ tệp đồng thời (đã quan sát %d)", st.io_limit,
                 st.io_max_observed);
    report_check(rep, st.lock_order_violations == 0, "Tuân thủ thứ tự khóa danh sách tác vụ trước khóa thống kê");
    report_line(rep, RPT_NOTE, "Chạy 'threadsync tasks' hoặc mở mục 11 để nhập lệnh tương tác.");
    taskmgr_destroy(tm);
    return 0;
}

/* ---------------- 12. benchmark ---------------- */

static const ts_param_def_t P_BENCH[] = {
    P_CHOICE("preset", "Cấu hình công việc", CH_PRESET, 0, "quick đo nhanh, full dùng bộ dữ liệu lớn"),
    P_INT("runs", "Số lần đo", 1, 50, 3, 1, "Chạy thêm một lần khởi động"),
    P_INT("max_threads", "Số luồng tối đa", 1, TS_MAX_DEMO_THREADS, 8, 1,
          "Đo với 1, 2, 4, ... luồng đến giới hạn này"),
    P_CHOICE("suites", "Nhóm phép đo", CH_SUITES, 0, ""),
    P_BOOL("csv", "Xuất CSV", 1, "results/benchmark_<timestamp>.csv"),
};
static const char *const D_BENCH[] = {
    "Đo thời gian và so sánh hiệu năng, có thể xuất kết quả ra tệp CSV.",
    NULL };

static int run_bench(const ts_param_values_t *v, ts_report_t *rep)
{
    bench_config_t cfg;
    bench_default_config(&cfg, v->v[0] == 0);
    cfg.runs = (int)v->v[1];
    cfg.thread_count_n = 0;
    for (int t = 1; t <= v->v[2] && cfg.thread_count_n < TS_BENCH_MAX_THREAD_COUNTS; t *= 2)
        cfg.thread_counts[cfg.thread_count_n++] = t;
    if (cfg.thread_counts[cfg.thread_count_n - 1] != v->v[2] &&
        cfg.thread_count_n < TS_BENCH_MAX_THREAD_COUNTS)
        cfg.thread_counts[cfg.thread_count_n++] = (int)v->v[2];
    static const unsigned SUITE_BITS[] = { BENCH_SUITE_ALL, BENCH_SUITE_COMPUTE, BENCH_SUITE_SYNC,
                                           BENCH_SUITE_POOL, BENCH_SUITE_PRODCONS };
    cfg.suites = SUITE_BITS[v->v[3]];
    cfg.write_csv = v->v[4] != 0;
    bench_result_t *res = calloc(1, sizeof *res);
    if (res == NULL)
        return ENOMEM;
    monitor_set_status("Đang đo hiệu năng, tạm dừng theo dõi để tránh ảnh hưởng kết quả");
    int rc = bench_run(&cfg, res);
    if (rc == 0)
        bench_report(&cfg, res, rep);
    free(res);
    return rc;
}

/* ---------------- 13. system information ---------------- */

static const char *const D_SYS[] = {
    "Xem hệ điều hành, CPU, trình biên dịch và các đặc tính POSIX.",
    "Kiểm tra trực tiếp đồng hồ, semaphore, khóa đọc/ghi và khóa có thời hạn.", NULL };

static int run_sysinfo(const ts_param_values_t *v, ts_report_t *rep)
{
    TS_UNUSED(v);
    sysinfo_report(rep);
    return 0;
}

/* ---------------- 14. logs ---------------- */

static const ts_param_def_t P_LOGS[] = {
    P_INT("lines", "Số dòng hiển thị", 1, 1000, 40, 10, ""),
    P_CHOICE("level", "Mức nhật ký thấp nhất", CH_LEVEL, 0, ""),
};
static const char *const D_LOGS[] = {
    "Mỗi dòng nhật ký ghi thời gian, mức độ, luồng và mô-đun.",
    "Hiển thị nhật ký phiên hiện tại hoặc các dòng cuối của tệp nhật ký.", NULL };

static int run_logs(const ts_param_values_t *v, ts_report_t *rep)
{
    size_t want = (size_t)v->v[0];
    ts_log_level_t min = (ts_log_level_t)v->v[1];
    ts_log_entry_t *entries = calloc(want, sizeof *entries);
    if (entries == NULL)
        return ENOMEM;
    size_t n = logger_snapshot(entries, want, min);
    report_kv(rep, "Tệp nhật ký", "%s", logger_file_path() ? logger_file_path() : "(trống)");
    report_kv(rep, "Số mục trong phiên", "Gỡ lỗi %llu, thông tin %llu, cảnh báo %llu, lỗi %llu",
              (unsigned long long)logger_total_count(TS_LOG_DEBUG),
              (unsigned long long)logger_total_count(TS_LOG_INFO),
              (unsigned long long)logger_total_count(TS_LOG_WARN),
              (unsigned long long)logger_total_count(TS_LOG_ERROR));
    /* The module run itself logs one line: hide it when it is the only one. */
    if (n > 1 || (n == 1 && strcmp(entries[0].module, MOD) != 0)) {
        report_header(rep, "Nhật ký gần đây trong phiên");
        for (size_t i = 0; i < n; i++)
            report_line(rep, RPT_TABLE_ROW, "%s %-5s %-12.12s %-10.10s %s", entries[i].time_text,
                        logger_level_name(entries[i].level), entries[i].thread,
                        entries[i].module, entries[i].message);
    } else if (logger_file_path() != NULL) {
        report_header(rep, "Các dòng cuối của %s", logger_file_path());
        logger_flush();
        FILE *fp = fopen(logger_file_path(), "r");
        if (fp == NULL) {
            report_line(rep, RPT_WARN, "Chưa có tệp nhật ký");
        } else {
            /* keep the last `want` lines in a small ring of strings */
            size_t cap = want > 200 ? 200 : want, count = 0, head = 0;
            char (*ring)[TS_REPORT_TEXT_LEN] = calloc(cap, sizeof *ring);
            char line[512];
            if (ring != NULL) {
                while (fgets(line, sizeof line, fp) != NULL) {
                    line[strcspn(line, "\r\n")] = '\0';
                    ts_strlcpy(ring[(head + count) % cap], line, TS_REPORT_TEXT_LEN);
                    if (count < cap)
                        count++;
                    else
                        head = (head + 1) % cap;
                }
                for (size_t i = 0; i < count; i++)
                    report_line(rep, RPT_TABLE_ROW, "%s", ring[(head + i) % cap]);
                free(ring);
            }
            fclose(fp);
        }
    }
    free(entries);
    return 0;
}

/* ---------------- table ---------------- */

#define PARAMS(p) p, (int)TS_ARRAY_LEN(p)

static const ts_module_t MODULES[] = {
    { 1, "threads", "Tạo và quản lý luồng", "Tạo, chờ và tách luồng, so sánh với tiến trình",
      D_THREADS, TS_MODULE_GENERIC, PARAMS(P_THREADS), run_threads },
    { 2, "compute", "Đơn luồng và đa luồng", "So sánh thời gian cho cùng công việc",
      D_COMPUTE, TS_MODULE_GENERIC, PARAMS(P_COMPUTE), run_compute },
    { 3, "race", "Tranh chấp dữ liệu và mất cập nhật", "Mất cập nhật, bán vượt tồn kho, sai lệch số dư", D_RACE,
      TS_MODULE_GENERIC, PARAMS(P_RACE), run_race },
    { 4, "mutex", "Mutex", "Khóa, thử khóa và theo dõi vùng tới hạn", D_MUTEX,
      TS_MODULE_GENERIC, PARAMS(P_MUTEX), run_mutex },
    { 5, "semaphore", "Semaphore", "Quản lý tài nguyên bằng sem_wait và sem_post", D_SEM,
      TS_MODULE_GENERIC, PARAMS(P_SEM), run_sem },
    { 6, "condvar", "Biến điều kiện", "Chờ, chờ có hạn và đánh thức", D_CV,
      TS_MODULE_GENERIC, PARAMS(P_CV), run_cv },
    { 7, "prodcons", "Bên tạo và bên tiêu thụ", "Bộ đệm vòng có giới hạn", D_PC, TS_MODULE_GENERIC,
      PARAMS(P_PC), run_pc },
    { 8, "rwlock", "Luồng đọc và luồng ghi", "So sánh khóa đọc/ghi với mutex", D_RW, TS_MODULE_GENERIC,
      PARAMS(P_RW), run_rw },
    { 9, "deadlock", "Phát hiện và ngăn bế tắc", "Đồ thị chờ, thứ tự khóa và thời hạn",
      D_DL, TS_MODULE_GENERIC, PARAMS(P_DL), run_dl },
    { 10, "pool", "Nhóm luồng", "Luồng xử lý và hàng đợi có giới hạn", D_POOL, TS_MODULE_GENERIC,
      PARAMS(P_POOL), run_pool },
    { 11, "tasks", "Hệ thống xử lý tác vụ đồng thời", "Điều phối, xử lý, thu kết quả và thống kê",
      D_TASKS, TS_MODULE_TASK_SYSTEM, TS_TASK_SYSTEM_PARAMS,
      (int)TS_ARRAY_LEN(TS_TASK_SYSTEM_PARAMS), run_tasks },
    { 12, "benchmark", "Đo hiệu năng", "Đo thời gian, thống kê và xuất CSV", D_BENCH,
      TS_MODULE_GENERIC, PARAMS(P_BENCH), run_bench },
    { 13, "sysinfo", "Thông tin hệ thống", "Hệ điều hành, CPU, trình biên dịch và POSIX", D_SYS,
      TS_MODULE_GENERIC, NULL, 0, run_sysinfo },
    { 14, "logs", "Xem nhật ký", "Các sự kiện gần đây", D_LOGS, TS_MODULE_LOGS, PARAMS(P_LOGS),
      run_logs },
};

const ts_module_t *modules_all(int *count)
{
    *count = (int)TS_ARRAY_LEN(MODULES);
    return MODULES;
}

const ts_module_t *modules_find(const char *name)
{
    long n;
    if (name == NULL)
        return NULL;
    if (ts_parse_long(name, 1, (long)TS_ARRAY_LEN(MODULES), &n) == 0)
        return &MODULES[n - 1];
    for (size_t i = 0; i < TS_ARRAY_LEN(MODULES); i++)
        if (ts_str_ieq(name, MODULES[i].key))
            return &MODULES[i];
    return NULL;
}

void modules_default_values(const ts_module_t *mod, ts_param_values_t *values)
{
    memset(values, 0, sizeof *values);
    for (int i = 0; i < mod->param_count && i < TS_MAX_PARAMS; i++)
        values->v[i] = mod->params[i].def;
}

int modules_param_index(const ts_module_t *mod, const char *key)
{
    for (int i = 0; i < mod->param_count; i++)
        if (ts_str_ieq(key, mod->params[i].key))
            return i;
    return -1;
}

int modules_set_value_text(const ts_module_t *mod, int index, const char *text,
                           ts_param_values_t *values, char *err, size_t errlen)
{
    const ts_param_def_t *p = &mod->params[index];
    long v;
    switch (p->kind) {
    case TS_PARAM_BOOL:
        if (ts_str_ieq(text, "1") || ts_str_ieq(text, "yes") || ts_str_ieq(text, "on") ||
            ts_str_ieq(text, "true"))
            v = 1;
        else if (ts_str_ieq(text, "0") || ts_str_ieq(text, "no") || ts_str_ieq(text, "off") ||
                 ts_str_ieq(text, "false"))
            v = 0;
        else {
            snprintf(err, errlen, "--%s nhận yes/no (1/0)", p->key);
            return EINVAL;
        }
        break;
    case TS_PARAM_CHOICE:
        v = -1;
        for (int c = 0; c < p->choice_count; c++)
            if (ts_str_ieq(text, p->choices[c]))
                v = c;
        if (v < 0) {
            char list[160] = "";
            for (int c = 0; c < p->choice_count; c++) {
                strncat(list, p->choices[c], sizeof list - strlen(list) - 1);
                if (c + 1 < p->choice_count)
                    strncat(list, "|", sizeof list - strlen(list) - 1);
            }
            snprintf(err, errlen, "--%s cần một giá trị trong danh sách: %s", p->key, list);
            return EINVAL;
        }
        break;
    default:
        if (ts_parse_long(text, p->min, p->max, &v) != 0) {
            snprintf(err, errlen, "--%s cần số nguyên trong [%ld, %ld]", p->key, p->min, p->max);
            return EINVAL;
        }
        break;
    }
    values->v[index] = v;
    return 0;
}

void modules_format_value(const ts_module_t *mod, int index, const ts_param_values_t *values,
                          char *buf, size_t len)
{
    const ts_param_def_t *p = &mod->params[index];
    long v = values->v[index];
    if (p->kind == TS_PARAM_BOOL)
        snprintf(buf, len, "%s", v ? "yes" : "no");
    else if (p->kind == TS_PARAM_CHOICE && v >= 0 && v < p->choice_count)
        snprintf(buf, len, "%s", p->choices[v]);
    else
        snprintf(buf, len, "%ld", v);
}

int modules_values_from_options(const ts_module_t *mod, ts_options_t *opts,
                                ts_param_values_t *values, char *err, size_t errlen)
{
    modules_default_values(mod, values);
    for (int i = 0; i < mod->param_count; i++) {
        const char *text = options_get(opts, mod->params[i].key);
        if (text != NULL && modules_set_value_text(mod, i, text, values, err, errlen) != 0)
            return EINVAL;
    }
    return options_check_unused(opts, err, errlen);
}

int modules_execute(const ts_module_t *mod, const ts_param_values_t *values, ts_report_t *rep)
{
    char title[96];
    snprintf(title, sizeof title, "%d. %s", mod->number, mod->title);
    report_init(rep, title);
    monitor_reset(mod->title);
    ts_clear_cancel();
    LOG_INFO(MOD, "Bắt đầu mô-đun %d (%s)", mod->number, mod->key);
    uint64_t t0 = ts_now_ns();
    int rc = mod->run(values, rep);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    if (rc != 0) {
        char eb[96];
        ts_strerror(rc, eb, sizeof eb);
        report_line(rep, RPT_BAD, "Mô-đun gặp lỗi: %s (xem nhật ký)", eb);
        LOG_ERROR(MOD, "Mô-đun %d (%s) thất bại: %s", mod->number, mod->key, eb);
        return rc;
    }
    if (ts_cancel_requested())
        report_line(rep, RPT_WARN, "Người dùng đã hủy, kết quả chưa đầy đủ");
    LOG_INFO(MOD, "Mô-đun %d (%s) xong sau %.1f ms, %d kiểm tra đạt / %d lỗi", mod->number,
             mod->key, ms, rep->checks_passed, rep->checks_failed);
    monitor_set_status("Hoàn tất sau %.1f ms", ms);
    return rep->checks_failed > 0 ? 1 : 0;
}
