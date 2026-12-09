/*
 * task_shell.c - Command interpreter for the Concurrent Task Processing
 * System. The same commands are used by the interactive CLI shell, by
 * script files (examples/tasks_demo.txt) and by the TUI command line.
 *
 * The shell only calls the thread-safe taskmgr_* API; it never touches the
 * registry directly.
 */
#include "task_shell.h"

#include "logger.h"
#include "platform.h"
#include "runtime.h"

#include <stdarg.h>
#include <stdlib.h>

#define MOD      "TaskShell"
#define MAX_ARGS 8
#define LINE_LEN 256

static void emit(tshell_out_fn out, void *ctx, const char *fmt, ...) TS_PRINTF_LIKE(3, 4);

static void emit(tshell_out_fn out, void *ctx, const char *fmt, ...)
{
    char line[LINE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    out(ctx, line);
}

void tshell_help(tshell_out_fn out, void *ctx)
{
    static const char *const LINES[] = {
        "Lệnh xử lý tác vụ:",
        "  submit prime <lo> <hi>        đếm số nguyên tố trong [lo, hi]",
        "  submit sum <count> [seed]     tính tổng dãy số được tạo",
        "  submit text \"<text>\"          thống kê từ và chữ cái",
        "  submit file <path>            đếm dòng, từ và byte trong tệp",
        "  submit checksum <path>        tính CRC-32 của tệp",
        "  submit block <bytes> [seed]   tạo khối dữ liệu và tính mã băm",
        "  batch <n> [type|mixed] [scale] gửi đồng thời n tác vụ mẫu",
        "  list [status] [n]             liệt kê tác vụ mới nhất trước, lọc theo pending, queued,",
        "                                running, completed, failed hoặc cancelled",
        "  show <id>                     xem thông tin và kết quả tác vụ",
        "  cancel <id> | cancel all      hủy tác vụ chưa bắt đầu",
        "  stats                         xem thống kê chung và theo loại",
        "  workers                       xem hàng đợi và các luồng xử lý",
        "  wait [timeout_ms]             chờ mọi tác vụ đã nhận kết thúc",
        "  sleep <ms>                    tạm dừng theo mili giây",
        "  help | quit                   xem trợ giúp hoặc thoát",
    };
    for (size_t i = 0; i < TS_ARRAY_LEN(LINES); i++)
        out(ctx, LINES[i]);
}

/* ---------------- submit ---------------- */

static int parse_u64_arg(const char *text, uint64_t min, uint64_t max, uint64_t *v,
                         const char *what, tshell_out_fn out, void *ctx)
{
    if (text == NULL || ts_parse_u64(text, min, max, v) != 0) {
        emit(out, ctx, "Lỗi: %s phải là số nguyên từ %llu đến %llu", what,
             (unsigned long long)min, (unsigned long long)max);
        return -1;
    }
    return 0;
}

static tshell_status_t do_submit_params(taskmgr_t *tm, const ts_task_params_t *p,
                                        tshell_out_fn out, void *ctx, bool quiet)
{
    char err[160];
    uint64_t id = 0;
    int rc = taskmgr_submit(tm, p, &id, err, sizeof err);
    if (rc != 0) {
        emit(out, ctx, "Lỗi: %s", err);
        return TSHELL_ERROR;
    }
    if (!quiet)
        emit(out, ctx, "Đã gửi tác vụ #%llu (%s)", (unsigned long long)id,
             taskmgr_type_name(p->type));
    return TSHELL_OK;
}

static tshell_status_t cmd_submit(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                  void *ctx)
{
    ts_task_params_t p;
    memset(&p, 0, sizeof p);
    if (argc < 3) {
        emit(out, ctx, "Cú pháp: submit <prime|sum|text|file|checksum|block> <đối số...>");
        return TSHELL_ERROR;
    }
    if (!taskmgr_parse_type(argv[1], &p.type)) {
        emit(out, ctx, "Loại tác vụ không hợp lệ '%s'", argv[1]);
        return TSHELL_ERROR;
    }
    switch (p.type) {
    case TASK_PRIME:
        if (argc != 4) {
            emit(out, ctx, "Cú pháp: submit prime <lo> <hi>");
            return TSHELL_ERROR;
        }
        if (parse_u64_arg(argv[2], 0, 10000000000ULL, &p.a, "lo", out, ctx) != 0 ||
            parse_u64_arg(argv[3], 0, 10000000000ULL, &p.b, "hi", out, ctx) != 0)
            return TSHELL_ERROR;
        break;
    case TASK_SUM:
    case TASK_BLOCK:
        if (argc > 4) {
            emit(out, ctx, "Cú pháp: submit %s <%s> [seed]", argv[1],
                 p.type == TASK_SUM ? "count" : "bytes");
            return TSHELL_ERROR;
        }
        if (parse_u64_arg(argv[2], 1,
                          p.type == TASK_SUM ? TS_TASK_MAX_RANGE : TS_TASK_MAX_BLOCK, &p.a,
                          p.type == TASK_SUM ? "count" : "bytes", out, ctx) != 0)
            return TSHELL_ERROR;
        p.b = 1;
        if (argc == 4 && parse_u64_arg(argv[3], 0, UINT64_MAX, &p.b, "seed", out, ctx) != 0)
            return TSHELL_ERROR;
        break;
    default: /* text / file / checksum: the rest of the line is one argument */
        if (argc != 3) {
            emit(out, ctx, "Cú pháp: submit %s %s (đặt trong ngoặc kép nếu có khoảng trắng)", argv[1],
                 p.type == TASK_TEXT ? "\"<text>\"" : "<path>");
            return TSHELL_ERROR;
        }
        if (strlen(argv[2]) >= sizeof p.text) {
            emit(out, ctx, "Đối số dài quá %zu ký tự", sizeof p.text - 1);
            return TSHELL_ERROR;
        }
        ts_strlcpy(p.text, argv[2], sizeof p.text);
        break;
    }
    return do_submit_params(tm, &p, out, ctx, false);
}

static void batch_params(ts_task_type_t type, int i, uint64_t scale, ts_task_params_t *p)
{
    static const char *const TEXTS[] = {
        "Các luồng cùng tiến trình chia sẻ không gian địa chỉ.",
        "Mutex bảo vệ vùng tới hạn. Biến điều kiện giúp luồng chờ một điều kiện.",
        "Các luồng có thể đọc đồng thời. Luồng ghi cần truy cập độc quyền.",
        "Bế tắc cần đủ bốn điều kiện Coffman.",
    };
    memset(p, 0, sizeof *p);
    p->type = type;
    switch (type) {
    case TASK_PRIME:
        p->a = (uint64_t)i * 5000U * scale + 1;
        p->b = p->a + 10000U * scale;
        break;
    case TASK_SUM:
        p->a = 100000U * scale;
        p->b = (uint64_t)i + 1;
        break;
    case TASK_BLOCK:
        p->a = 65536U * scale;
        p->b = (uint64_t)i + 1;
        break;
    case TASK_TEXT:
        ts_strlcpy(p->text, TEXTS[i % 4], sizeof p->text);
        break;
    default: /* file tasks use the bundled sample */
        ts_strlcpy(p->text, "data/sample.txt", sizeof p->text);
        break;
    }
}

static tshell_status_t cmd_batch(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                 void *ctx)
{
    long n = 0, scale = 1;
    bool mixed = true;
    ts_task_type_t type = TASK_PRIME;
    if (argc < 2 || argc > 4 || ts_parse_long(argv[1], 1, 100000, &n) != 0) {
        emit(out, ctx, "Cú pháp: batch <n 1..100000> [loại|mixed] [hệ số 1..20]");
        return TSHELL_ERROR;
    }
    if (argc >= 3 && !ts_str_ieq(argv[2], "mixed")) {
        if (!taskmgr_parse_type(argv[2], &type)) {
            emit(out, ctx, "Loại tác vụ không hợp lệ '%s'", argv[2]);
            return TSHELL_ERROR;
        }
        mixed = false;
    }
    if (argc == 4 && ts_parse_long(argv[3], 1, 20, &scale) != 0) {
        emit(out, ctx, "Hệ số phải từ 1 đến 20");
        return TSHELL_ERROR;
    }
    static const ts_task_type_t MIX[] = { TASK_PRIME, TASK_SUM, TASK_BLOCK, TASK_TEXT,
                                          TASK_CHECKSUM, TASK_PRIME, TASK_SUM, TASK_FILE_STATS };
    long ok = 0;
    for (long i = 0; i < n; i++) {
        ts_task_params_t p;
        batch_params(mixed ? MIX[i % (long)TS_ARRAY_LEN(MIX)] : type, (int)i, (uint64_t)scale,
                     &p);
        if (do_submit_params(tm, &p, out, ctx, true) != TSHELL_OK)
            break;
        ok++;
    }
    emit(out, ctx, "Đã gửi %ld trong %ld tác vụ", ok, n);
    return ok == n ? TSHELL_OK : TSHELL_ERROR;
}

/* ---------------- queries ---------------- */

static tshell_status_t cmd_list(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                void *ctx)
{
    int filter = -1;
    long limit = 20;
    for (int i = 1; i < argc; i++) {
        ts_task_status_t st;
        long v;
        if (taskmgr_parse_status(argv[i], &st))
            filter = (int)st;
        else if (ts_parse_long(argv[i], 1, 1000, &v) == 0)
            limit = v;
        else {
            emit(out, ctx, "Cú pháp: list [trạng thái] [n 1..1000]");
            return TSHELL_ERROR;
        }
    }
    ts_task_record_t *recs = calloc((size_t)limit, sizeof *recs);
    if (recs == NULL) {
        emit(out, ctx, "Không đủ bộ nhớ");
        return TSHELL_ERROR;
    }
    size_t n = taskmgr_list(tm, recs, (size_t)limit, 0, true, filter);
    emit(out, ctx, "%-6s %-9s %-10s %-6s %-10s %-10s %s", "ID", "LOẠI", "TRẠNG THÁI", "LUỒNG",
         "CHỜ", "XỬ LÝ", "KẾT QUẢ / LỖI");
    for (size_t i = 0; i < n; i++) {
        const ts_task_record_t *r = &recs[i];
        char wait[24] = "-", exec[24] = "-", worker[16] = "-";
        if (r->start_ns != 0)
            ts_format_duration(r->wait_ns, wait, sizeof wait);
        if (r->status == TASK_COMPLETED || r->status == TASK_FAILED)
            ts_format_duration(r->exec_ns, exec, sizeof exec);
        if (r->worker_id > 0)
            snprintf(worker, sizeof worker, "W%02d", r->worker_id);
        emit(out, ctx, "%-6llu %-9s %-10s %-6s %-10s %-10s %.120s", (unsigned long long)r->id,
             taskmgr_type_name(r->type), taskmgr_status_name(r->status), worker, wait, exec,
             r->error[0] != '\0' ? r->error : r->result_text);
    }
    if (n == 0)
        emit(out, ctx, "(không có tác vụ%s)", filter >= 0 ? " có trạng thái này" : "");
    free(recs);
    return TSHELL_OK;
}

static void describe_params(const ts_task_record_t *r, char *buf, size_t len)
{
    const ts_task_params_t *p = &r->params;
    switch (p->type) {
    case TASK_PRIME:
        snprintf(buf, len, "miền [%llu, %llu]", (unsigned long long)p->a,
                 (unsigned long long)p->b);
        break;
    case TASK_SUM:
        snprintf(buf, len, "%llu phần tử, hạt giống %llu", (unsigned long long)p->a,
                 (unsigned long long)p->b);
        break;
    case TASK_BLOCK:
        snprintf(buf, len, "%llu byte, hạt giống %llu", (unsigned long long)p->a,
                 (unsigned long long)p->b);
        break;
    default:
        snprintf(buf, len, "\"%.100s\"", p->text);
        break;
    }
}

static tshell_status_t cmd_show(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                void *ctx)
{
    uint64_t id;
    ts_task_record_t r;
    if (argc != 2 || ts_parse_u64(argv[1], 1, UINT64_MAX, &id) != 0) {
        emit(out, ctx, "Cú pháp: show <id>");
        return TSHELL_ERROR;
    }
    if (taskmgr_get(tm, id, &r) != 0) {
        emit(out, ctx, "Không có tác vụ #%llu", (unsigned long long)id);
        return TSHELL_ERROR;
    }
    char params[128], buf[24];
    describe_params(&r, params, sizeof params);
    emit(out, ctx, "Tác vụ #%llu", (unsigned long long)r.id);
    emit(out, ctx, "  Loại: %s", taskmgr_type_name(r.type));
    emit(out, ctx, "  Tham số: %s", params);
    emit(out, ctx, "  Trạng thái: %s", taskmgr_status_name(r.status));
    if (r.worker_id > 0)
        emit(out, ctx, "  Luồng xử lý: %02d", r.worker_id);
    if (r.start_ns != 0) {
        ts_format_duration(r.wait_ns, buf, sizeof buf);
        emit(out, ctx, "  Chờ từ khi gửi đến khi chạy: %s", buf);
    }
    if (r.status == TASK_COMPLETED || r.status == TASK_FAILED) {
        ts_format_duration(r.exec_ns, buf, sizeof buf);
        emit(out, ctx, "  Thời gian xử lý: %s", buf);
    }
    if (r.result_text[0] != '\0')
        emit(out, ctx, "  Kết quả: %s", r.result_text);
    if (r.error[0] != '\0')
        emit(out, ctx, "  Lỗi: %s", r.error);
    return TSHELL_OK;
}

static tshell_status_t cmd_cancel(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                  void *ctx)
{
    uint64_t id;
    if (argc != 2) {
        emit(out, ctx, "Cú pháp: cancel <id> | cancel all");
        return TSHELL_ERROR;
    }
    if (ts_str_ieq(argv[1], "all")) {
        size_t cancelled = 0;
        ts_task_record_t recs[64];
        static const ts_task_status_t WHICH[] = { TASK_PENDING, TASK_QUEUED };
        for (size_t w = 0; w < TS_ARRAY_LEN(WHICH); w++) {
            size_t n;
            /* Re-list until nothing in that state is left (tasks keep moving). */
            while ((n = taskmgr_list(tm, recs, TS_ARRAY_LEN(recs), 0, false, (int)WHICH[w])) > 0) {
                size_t done = 0;
                for (size_t i = 0; i < n; i++)
                    if (taskmgr_cancel(tm, recs[i].id) == 0)
                        done++;
                cancelled += done;
                if (done == 0)
                    break;
            }
        }
        emit(out, ctx, "Đã hủy %zu tác vụ. Tác vụ đang chạy sẽ tiếp tục đến khi xong.", cancelled);
        return TSHELL_OK;
    }
    if (ts_parse_u64(argv[1], 1, UINT64_MAX, &id) != 0) {
        emit(out, ctx, "Cú pháp: cancel <id> | cancel all");
        return TSHELL_ERROR;
    }
    int rc = taskmgr_cancel(tm, id);
    if (rc == ENOENT) {
        emit(out, ctx, "Không có tác vụ #%llu", (unsigned long long)id);
        return TSHELL_ERROR;
    }
    if (rc == EBUSY) {
        emit(out, ctx, "Tác vụ #%llu đã chạy hoặc kết thúc. Chỉ hủy được tác vụ đang chờ.", (unsigned long long)id);
        return TSHELL_ERROR;
    }
    emit(out, ctx, "Đã hủy tác vụ #%llu", (unsigned long long)id);
    return TSHELL_OK;
}

static tshell_status_t cmd_stats(taskmgr_t *tm, tshell_out_fn out, void *ctx)
{
    taskmgr_stats_t st;
    char up[24];
    taskmgr_get_stats(tm, &st);
    ts_format_duration(st.uptime_ns, up, sizeof up);
    emit(out, ctx, "Hệ thống %s, %d luồng, giới hạn I/O %d (đang dùng %d, cao nhất %d), thời gian hoạt động %s",
         st.accepting ? "đang nhận tác vụ" : "đang hoàn tất tác vụ", st.workers, st.io_limit, st.io_active,
         st.io_max_observed, up);
    emit(out, ctx, "Tác vụ: đã gửi %llu | chờ điều phối %llu | trong hàng %llu | đang chạy %llu",
         (unsigned long long)st.submitted, (unsigned long long)st.pending,
         (unsigned long long)st.queued, (unsigned long long)st.running);
    emit(out, ctx, "        hoàn tất %llu | thất bại %llu | đã hủy %llu",
         (unsigned long long)st.completed, (unsigned long long)st.failed,
         (unsigned long long)st.cancelled);
    emit(out, ctx, "Chờ trung bình %.3f ms | xử lý trung bình %.3f ms | thông lượng %.2f tác vụ/s",
         st.avg_wait_ms, st.avg_exec_ms, st.throughput);
    emit(out, ctx, "Số lần vi phạm thứ tự khóa: %ld", st.lock_order_violations);
    emit(out, ctx, "%-9s %9s %9s %7s %9s %11s %11s %11s", "LOẠI", "ĐÃ GỬI", "HOÀN TẤT",
         "THẤT BẠI", "ĐÃ HỦY", "XỬ LÝ TB", "NHỎ NHẤT", "LỚN NHẤT");
    for (int t = 0; t < TASK_TYPE_COUNT; t++) {
        const taskmgr_type_stats_t *s = &st.per_type[t];
        if (s->submitted == 0)
            continue;
        uint64_t fin = s->completed + s->failed;
        emit(out, ctx, "%-9s %9llu %9llu %7llu %9llu %8.3f ms %8.3f ms %8.3f ms",
             taskmgr_type_name((ts_task_type_t)t), (unsigned long long)s->submitted,
             (unsigned long long)s->completed, (unsigned long long)s->failed,
             (unsigned long long)s->cancelled,
             fin ? ts_ns_to_ms(s->exec_ns_total) / (double)fin : 0.0,
             ts_ns_to_ms(s->exec_ns_min), ts_ns_to_ms(s->exec_ns_max));
    }
    return TSHELL_OK;
}

static tshell_status_t cmd_workers(taskmgr_t *tm, tshell_out_fn out, void *ctx)
{
    ts_pool_snapshot_t snap;
    taskmgr_pool_snapshot(tm, &snap);
    emit(out, ctx, "Nhóm %d luồng, %d bận | hàng đợi %zu/%zu (cao nhất %zu) | bên điều phối chờ %llu lần do hàng đầy",
         snap.workers, snap.busy, snap.queue.count, snap.queue.capacity, snap.queue.high_water,
         (unsigned long long)snap.queue.producer_waits);
    for (int i = 0; i < snap.workers; i++) {
        const ts_pool_worker_stats_t *w = &snap.worker[i];
        char busy[24], cur[24] = "";
        ts_format_duration(w->busy_ns, busy, sizeof busy);
        if (w->state == POOL_WORKER_BUSY)
            snprintf(cur, sizeof cur, "Tác vụ #%llu", (unsigned long long)w->current_tag);
        double util = snap.uptime_ns ? 100.0 * (double)w->busy_ns / (double)snap.uptime_ns : 0;
        emit(out, ctx, "  Luồng-%02d %-8s xong %-6llu lỗi %-4llu bận %-10s (%5.1f%%) %s",
             i + 1, pool_worker_state_name(w->state), (unsigned long long)w->tasks_done,
             (unsigned long long)w->tasks_failed, busy, util, cur);
    }
    return TSHELL_OK;
}

static tshell_status_t cmd_wait(taskmgr_t *tm, int argc, char **argv, tshell_out_fn out,
                                void *ctx)
{
    long timeout = -1;
    if (argc > 2 || (argc == 2 && ts_parse_long(argv[1], 0, 3600000, &timeout) != 0)) {
        emit(out, ctx, "Cú pháp: wait [timeout_ms 0..3600000]");
        return TSHELL_ERROR;
    }
    uint64_t t0 = ts_now_ns();
    int rc = taskmgr_wait_all(tm, timeout);
    double ms = ts_ns_to_ms(ts_now_ns() - t0);
    if (rc == ETIMEDOUT) {
        emit(out, ctx, "Hết hạn sau %.0f ms, vẫn còn tác vụ đang chạy", ms);
        return TSHELL_ERROR;
    }
    if (rc == EINTR) {
        emit(out, ctx, "Ngừng chờ sau %.0f ms", ms);
        return TSHELL_ERROR;
    }
    emit(out, ctx, "Tất cả tác vụ đã xong (chờ %.1f ms)", ms);
    return TSHELL_OK;
}

tshell_status_t tshell_execute(taskmgr_t *tm, const char *line, tshell_out_fn out, void *ctx)
{
    char buf[LINE_LEN + 64];
    char *argv[MAX_ARGS];
    if (strlen(line) >= sizeof buf) {
        emit(out, ctx, "Dòng lệnh quá dài");
        return TSHELL_ERROR;
    }
    ts_strlcpy(buf, line, sizeof buf);
    char *trimmed = ts_trim(buf);
    if (trimmed[0] == '\0' || trimmed[0] == '#')
        return TSHELL_OK;
    int argc = ts_split_args(trimmed, argv, MAX_ARGS);
    if (argc < 0) {
        emit(out, ctx, "Quá nhiều đối số hoặc thiếu dấu ngoặc kép");
        return TSHELL_ERROR;
    }
    if (argc == 0)
        return TSHELL_OK;
    const char *cmd = argv[0];
    if (ts_str_ieq(cmd, "help") || ts_str_ieq(cmd, "?")) {
        tshell_help(out, ctx);
        return TSHELL_OK;
    }
    if (ts_str_ieq(cmd, "quit") || ts_str_ieq(cmd, "exit") || ts_str_ieq(cmd, "q"))
        return TSHELL_QUIT;
    if (ts_str_ieq(cmd, "submit"))
        return cmd_submit(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "batch"))
        return cmd_batch(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "list") || ts_str_ieq(cmd, "ls"))
        return cmd_list(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "show"))
        return cmd_show(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "cancel"))
        return cmd_cancel(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "stats"))
        return cmd_stats(tm, out, ctx);
    if (ts_str_ieq(cmd, "workers") || ts_str_ieq(cmd, "pool"))
        return cmd_workers(tm, out, ctx);
    if (ts_str_ieq(cmd, "wait"))
        return cmd_wait(tm, argc, argv, out, ctx);
    if (ts_str_ieq(cmd, "sleep")) {
        long ms;
        if (argc != 2 || ts_parse_long(argv[1], 0, 60000, &ms) != 0) {
            emit(out, ctx, "Cú pháp: sleep <ms 0..60000>");
            return TSHELL_ERROR;
        }
        ts_pause_ms(ms);
        return TSHELL_OK;
    }
    emit(out, ctx, "Lệnh '%s' không hợp lệ (gõ 'help' để xem trợ giúp)", cmd);
    return TSHELL_ERROR;
}

/* ---------------- front ends ---------------- */

static void stdout_out(void *ctx, const char *line)
{
    TS_UNUSED(ctx);
    fputs(line, stdout);
    fputc('\n', stdout);
}

int tshell_interactive(taskmgr_t *tm)
{
    char line[LINE_LEN];
    printf("Hệ thống xử lý tác vụ đồng thời. Gõ 'help' để xem lệnh hoặc 'quit' để thoát.\n");
    for (;;) {
        if (runtime_interrupted()) {
            printf("\nĐã ngắt\n");
            break;
        }
        printf("tasks> ");
        fflush(stdout);
        if (fgets(line, sizeof line, stdin) == NULL) {
            if (ferror(stdin) && errno == EINTR && !runtime_interrupted()) {
                clearerr(stdin);
                continue;
            }
            printf("\n");
            break; /* EOF or Ctrl+C */
        }
        if (strchr(line, '\n') == NULL && !feof(stdin)) {
            int c;
            while ((c = getchar()) != '\n' && c != EOF) {
            }
            printf("Dòng quá dài (tối đa %d ký tự)\n", LINE_LEN - 2);
            continue;
        }
        if (tshell_execute(tm, line, stdout_out, NULL) == TSHELL_QUIT)
            break;
    }
    return 0;
}

int tshell_run_script(taskmgr_t *tm, const char *path, tshell_out_fn out, void *ctx)
{
    FILE *fp = fopen(path, "r");
    char line[LINE_LEN];
    int errors = 0, lineno = 0;
    if (fp == NULL) {
        char eb[96];
        ts_strerror(errno, eb, sizeof eb);
        emit(out, ctx, "Không thể mở tệp lệnh '%s': %s", path, eb);
        return -1;
    }
    LOG_INFO(MOD, "Đang chạy tệp lệnh %s", path);
    while (fgets(line, sizeof line, fp) != NULL) {
        lineno++;
        if (runtime_interrupted() || ts_cancel_requested()) {
            emit(out, ctx, "Đã ngắt tệp lệnh tại dòng %d", lineno);
            break;
        }
        if (strchr(line, '\n') == NULL && !feof(fp)) {
            int c;
            while ((c = fgetc(fp)) != '\n' && c != EOF) {
            }
            emit(out, ctx, "Dòng %d trong tệp lệnh quá dài", lineno);
            errors++;
            continue;
        }
        char *cmd = ts_trim(line);
        if (cmd[0] == '\0' || cmd[0] == '#')
            continue;
        emit(out, ctx, "> %s", cmd);
        tshell_status_t st = tshell_execute(tm, cmd, out, ctx);
        if (st == TSHELL_QUIT)
            break;
        if (st == TSHELL_ERROR) {
            errors++;
            LOG_WARN(MOD, "Tệp lệnh %s, lỗi tại dòng %d: %s", path, lineno, cmd);
        }
    }
    if (ferror(fp)) {
        emit(out, ctx, "Lỗi đọc tệp lệnh tại dòng %d", lineno);
        errors++;
    }
    fclose(fp);
    return errors;
}
