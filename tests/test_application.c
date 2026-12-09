/*
 * test_application.c - Module 11 (task processing system), the command
 * shell, the module registry, the benchmark and small utilities.
 */
#include "test_framework.h"

#include "benchmark.h"
#include "modules.h"
#include "options.h"
#include "race_condition.h"
#include "task_manager.h"
#include "task_shell.h"
#include "workloads.h"

#define TMP_FILE "tests/tmp_sample.txt"
static const char TMP_TEXT[] = "hello world\nsecond line\n";

static void write_tmp_file(void)
{
    FILE *fp = fopen(TMP_FILE, "wb"); /* binary: exact byte count everywhere */
    if (fp != NULL) {
        fputs(TMP_TEXT, fp);
        fclose(fp);
    }
}

static uint64_t submit_ok(taskmgr_t *tm, ts_task_type_t type, uint64_t a, uint64_t b,
                          const char *text)
{
    ts_task_params_t p;
    memset(&p, 0, sizeof p);
    p.type = type;
    p.a = a;
    p.b = b;
    if (text != NULL)
        ts_strlcpy(p.text, text, sizeof p.text);
    char err[128];
    uint64_t id = 0;
    if (taskmgr_submit(tm, &p, &id, err, sizeof err) != 0)
        printf("  submit failed: %s\n", err);
    return id;
}

static void test_task_results(void)
{
    TF_SECTION("task system: results of every task type");
    write_tmp_file();
    taskmgr_config_t cfg = { 3, 4, 1, 200 };
    taskmgr_t *tm = NULL;
    TF_CHECK(taskmgr_create(&tm, &cfg) == 0, "task system created (3 workers, queue 4)");
    uint64_t id_prime = submit_ok(tm, TASK_PRIME, 1, 100, NULL);
    uint64_t id_sum = submit_ok(tm, TASK_SUM, 1000, 7, NULL);
    uint64_t id_text = submit_ok(tm, TASK_TEXT, 0, 0, "one two  three");
    uint64_t id_file = submit_ok(tm, TASK_FILE_STATS, 0, 0, TMP_FILE);
    uint64_t id_crc = submit_ok(tm, TASK_CHECKSUM, 0, 0, TMP_FILE);
    uint64_t id_block = submit_ok(tm, TASK_BLOCK, 4096, 3, NULL);
    uint64_t id_missing = submit_ok(tm, TASK_FILE_STATS, 0, 0, "tests/no-such-file.txt");
    TF_CHECK(taskmgr_wait_all(tm, 20000) == 0, "all tasks finished before the timeout");

    ts_task_record_t r;
    taskmgr_get(tm, id_prime, &r);
    TF_CHECK(r.status == TASK_COMPLETED && r.result_value == 25, "25 primes in [1, 100] (%llu)",
             (unsigned long long)r.result_value);
    TF_CHECK(r.worker_id >= 1 && r.end_ns >= r.start_ns && r.start_ns >= r.submit_ns,
             "timestamps ordered submit <= start <= end, worker recorded");
    taskmgr_get(tm, id_sum, &r);
    TF_CHECK(r.status == TASK_COMPLETED && r.result_value == ts_generated_sum(1000, 7),
             "generated sum matches a direct computation");
    taskmgr_get(tm, id_text, &r);
    TF_CHECK(r.status == TASK_COMPLETED && r.result_value == 3, "text has 3 words");
    taskmgr_get(tm, id_file, &r);
    TF_CHECK(r.status == TASK_COMPLETED && r.result_value == strlen(TMP_TEXT),
             "file task counted %llu bytes", (unsigned long long)r.result_value);
    taskmgr_get(tm, id_crc, &r);
    TF_CHECK(r.status == TASK_COMPLETED &&
                 r.result_value == ts_crc32(TMP_TEXT, strlen(TMP_TEXT)),
             "file CRC-32 matches ts_crc32 of the same bytes");
    uint8_t buf[4096];
    ts_block_generate(buf, sizeof buf, 3);
    taskmgr_get(tm, id_block, &r);
    TF_CHECK(r.status == TASK_COMPLETED &&
                 r.result_value == ts_fnv1a64(buf, sizeof buf, TS_FNV1A64_INIT),
             "block hash matches a direct computation");
    taskmgr_get(tm, id_missing, &r);
    TF_CHECK(r.status == TASK_FAILED && r.error[0] != '\0', "missing file -> FAILED: %s",
             r.error);

    taskmgr_stats_t st;
    taskmgr_get_stats(tm, &st);
    TF_CHECK(st.completed == 6 && st.failed == 1, "stats: 6 completed, 1 failed");
    TF_CHECK(st.io_max_observed <= 1, "I/O semaphore kept file tasks to 1 at a time (max %d)",
             st.io_max_observed);
    TF_CHECK(taskmgr_cancel(tm, id_prime) == EBUSY, "cancelling a finished task -> EBUSY");
    TF_CHECK(taskmgr_cancel(tm, 9999) == ENOENT, "cancelling an unknown id -> ENOENT");
    taskmgr_destroy(tm);
    remove(TMP_FILE);
}

static void test_task_validation_and_limits(void)
{
    TF_SECTION("task system: validation, registry limit, cancel, drain");
    char err[128];
    ts_task_params_t p;
    memset(&p, 0, sizeof p);
    p.type = TASK_PRIME;
    p.a = 10;
    p.b = 5;
    TF_CHECK(taskmgr_validate_params(&p, err, sizeof err) == EINVAL, "lo > hi rejected");
    p.type = TASK_TEXT;
    TF_CHECK(taskmgr_validate_params(&p, err, sizeof err) == EINVAL, "empty text rejected");
    p.type = TASK_BLOCK;
    p.a = 0;
    TF_CHECK(taskmgr_validate_params(&p, err, sizeof err) == EINVAL, "0-byte block rejected");
    taskmgr_config_t bad = { 0, 4, 1, 10 };
    TF_CHECK(taskmgr_validate_config(&bad, err, sizeof err) == EINVAL, "0 workers rejected");

    taskmgr_config_t cfg = { 1, 1, 1, 6 };
    taskmgr_t *tm = NULL;
    taskmgr_create(&tm, &cfg);
    uint64_t last = 0;
    for (int i = 0; i < 6; i++)
        last = submit_ok(tm, TASK_PRIME, 1, 300000, NULL); /* ~tens of ms each */
    int crc = taskmgr_cancel(tm, last);
    TF_CHECK(crc == 0, "the last of 6 queued tasks can be cancelled (rc %d)", crc);
    memset(&p, 0, sizeof p);
    p.type = TASK_SUM;
    p.a = 10;
    TF_CHECK(taskmgr_submit(tm, &p, NULL, err, sizeof err) == ENOSPC,
             "7th task refused: registry full (%s)", err);
    taskmgr_drain(tm);
    TF_CHECK(taskmgr_submit(tm, &p, NULL, err, sizeof err) == ECANCELED,
             "submit after drain refused");
    taskmgr_stats_t st;
    taskmgr_get_stats(tm, &st);
    TF_CHECK(st.submitted == st.completed + st.failed + st.cancelled && st.cancelled == 1,
             "final accounting: %llu = %llu + %llu + %llu", (unsigned long long)st.submitted,
             (unsigned long long)st.completed, (unsigned long long)st.failed,
             (unsigned long long)st.cancelled);
    ts_task_record_t r;
    taskmgr_get(tm, last, &r);
    TF_CHECK(r.status == TASK_CANCELLED && r.worker_id == 0, "cancelled task never ran");
    taskmgr_destroy(tm);
}

typedef struct {
    taskmgr_t *tm;
    int        n;
    int        ok;
} stress_arg_t;

static void *stress_submitter(void *p)
{
    stress_arg_t *a = p;
    for (int i = 0; i < a->n; i++)
        if (submit_ok(a->tm, TASK_SUM, 200, (uint64_t)i, NULL) != 0)
            a->ok++;
    return NULL;
}

static void test_task_stress(void)
{
    TF_SECTION("task system: 4 submitter threads x 500 tasks");
    taskmgr_config_t cfg = { 4, 8, 2, 4000 };
    taskmgr_t *tm = NULL;
    taskmgr_create(&tm, &cfg);
    pthread_t t[4];
    stress_arg_t a[4];
    for (int i = 0; i < 4; i++) {
        a[i] = (stress_arg_t){ tm, 500, 0 };
        pthread_create(&t[i], NULL, stress_submitter, &a[i]);
    }
    int ok = 0;
    for (int i = 0; i < 4; i++) {
        pthread_join(t[i], NULL);
        ok += a[i].ok;
    }
    TF_CHECK(ok == 2000, "2000 submissions accepted");
    TF_CHECK(taskmgr_wait_all(tm, 60000) == 0, "all finished");
    taskmgr_stats_t st;
    taskmgr_get_stats(tm, &st);
    TF_CHECK(st.completed == 2000 && st.failed == 0, "2000 completed");
    TF_CHECK(st.lock_order_violations == 0, "no lock-order violation under stress");
    ts_task_record_t *recs = calloc(2000, sizeof *recs);
    size_t n = taskmgr_list(tm, recs, 2000, 0, false, TASK_COMPLETED);
    bool ids_ok = n == 2000;
    for (size_t i = 0; i < n && ids_ok; i++)
        ids_ok = recs[i].id == i + 1;
    TF_CHECK(ids_ok, "ids are unique and dense 1..2000");
    free(recs);
    taskmgr_destroy(tm);
}

static int g_lines;
static void count_lines(void *ctx, const char *line)
{
    (void)ctx;
    (void)line;
    g_lines++;
}

static void test_shell(void)
{
    TF_SECTION("task shell commands");
    taskmgr_config_t cfg = { 2, 4, 1, 100 };
    taskmgr_t *tm = NULL;
    taskmgr_create(&tm, &cfg);
    TF_CHECK(tshell_execute(tm, "submit prime 1 1000", count_lines, NULL) == TSHELL_OK,
             "submit prime");
    TF_CHECK(tshell_execute(tm, "submit text \"quoted words here\"", count_lines, NULL) ==
                 TSHELL_OK, "submit text with quotes");
    TF_CHECK(tshell_execute(tm, "batch 10 mixed", count_lines, NULL) == TSHELL_OK, "batch 10");
    TF_CHECK(tshell_execute(tm, "wait 20000", count_lines, NULL) == TSHELL_OK, "wait");
    TF_CHECK(tshell_execute(tm, "submit prime x y", count_lines, NULL) == TSHELL_ERROR,
             "invalid numbers rejected");
    TF_CHECK(tshell_execute(tm, "submit nothing 1", count_lines, NULL) == TSHELL_ERROR,
             "unknown task type rejected");
    TF_CHECK(tshell_execute(tm, "frobnicate", count_lines, NULL) == TSHELL_ERROR,
             "unknown command rejected");
    TF_CHECK(tshell_execute(tm, "a b c d e f g h i j k", count_lines, NULL) == TSHELL_ERROR,
             "too many arguments rejected");
    g_lines = 0;
    tshell_status_t ls = tshell_execute(tm, "list", count_lines, NULL);
    TF_CHECK(ls == TSHELL_OK && g_lines >= 12, "list prints the header and the tasks (%d lines)",
             g_lines);
    TF_CHECK(tshell_execute(tm, "show 1", count_lines, NULL) == TSHELL_OK, "show 1");
    TF_CHECK(tshell_execute(tm, "stats", count_lines, NULL) == TSHELL_OK, "stats");
    TF_CHECK(tshell_execute(tm, "workers", count_lines, NULL) == TSHELL_OK, "workers");
    TF_CHECK(tshell_execute(tm, "# comment", count_lines, NULL) == TSHELL_OK, "comment ignored");
    TF_CHECK(tshell_execute(tm, "quit", count_lines, NULL) == TSHELL_QUIT, "quit");
    taskmgr_stats_t st;
    taskmgr_get_stats(tm, &st);
    const char *script = "tests/tmp_long_line.txt";
    FILE *fp = fopen(script, "w");
    if (fp) {
        for (int i = 0; i < 255; i++)
            fputc(' ', fp);
        fputs("submit prime 1 5\n", fp);
        fclose(fp);
        TF_CHECK(tshell_run_script(tm, script, count_lines, NULL) == 1,
                 "overlong script command rejected as a single line");
        remove(script);
        taskmgr_get_stats(tm, &st);
    } else {
        TF_CHECK(false, "create long script fixture");
    }
    TF_CHECK(st.submitted == 12 && st.completed + st.failed == 12, "12 tasks processed");
    taskmgr_destroy(tm);
}

static void test_modules_and_options(void)
{
    TF_SECTION("module registry and option parsing");
    int n;
    modules_all(&n);
    TF_CHECK(n == 14, "14 menu entries");
    const ts_module_t *m = modules_find("3");
    TF_CHECK(m != NULL && strcmp(m->key, "race") == 0, "module 3 is race");
    TF_CHECK(modules_find("deadlock") != NULL && modules_find("15") == NULL, "lookup by name");
    char *argv[] = { "x", "--threads", "8", "--mode=atomic", "--yield", "0" };
    ts_options_t opts;
    char err[200];
    TF_CHECK(options_parse(6, argv, 1, &opts, err, sizeof err) == 0, "options parsed");
    ts_param_values_t v;
    TF_CHECK(modules_values_from_options(m, &opts, &v, err, sizeof err) == 0 && v.v[2] == 8 &&
                 v.v[1] == RACE_MODE_ATOMIC && v.v[4] == 0,
             "values: threads 8, mode atomic, yield 0");
    char *argv2[] = { "x", "--threads", "1" };
    options_parse(3, argv2, 1, &opts, err, sizeof err);
    TF_CHECK(modules_values_from_options(m, &opts, &v, err, sizeof err) == EINVAL,
             "race with 1 thread rejected: %s", err);
    char *argv3[] = { "x", "--bogus", "1" };
    options_parse(3, argv3, 1, &opts, err, sizeof err);
    TF_CHECK(modules_values_from_options(m, &opts, &v, err, sizeof err) != 0,
             "unknown option rejected: %s", err);
    char *argv4[] = { "x", "--a", "1", "--a", "2" };
    TF_CHECK(options_parse(5, argv4, 1, &opts, err, sizeof err) == EINVAL,
             "duplicate option rejected");

    long lv;
    TF_CHECK(ts_parse_long("42", 0, 100, &lv) == 0 && lv == 42, "parse 42");
    TF_CHECK(ts_parse_long("101", 0, 100, &lv) != 0, "out of range rejected");
    TF_CHECK(ts_parse_long("12abc", 0, 100, &lv) != 0, "trailing garbage rejected");
    char line[] = "submit text \"a b\"";
    char *args[4];
    TF_CHECK(ts_split_args(line, args, 4) == 3 && strcmp(args[2], "a b") == 0,
             "split_args keeps quoted words together");

    ts_report_t *rep = calloc(1, sizeof *rep);
    const ts_module_t *sys = modules_find("sysinfo");
    modules_default_values(sys, &v);
    int rc = modules_execute(sys, &v, rep);
    TF_CHECK((rc == 0 || rc == 1) && rep->count > 10,
             "system information module ran (%d lines, %d checks failed)", rep->count,
             rep->checks_failed);
    free(rep);
}

static void test_benchmark(void)
{
    TF_SECTION("benchmark (tiny configuration, no CSV)");
    bench_config_t cfg;
    bench_default_config(&cfg, true);
    cfg.runs = 2;
    cfg.warmup = 0;
    cfg.thread_counts[0] = 1;
    cfg.thread_counts[1] = 2;
    cfg.thread_count_n = 2;
    cfg.array_size = 100000;
    cfg.prime_limit = 20000;
    cfg.counter_ops = 20000;
    cfg.pool_tasks = 40;
    cfg.pc_items = 2000;
    cfg.write_csv = false;
    char err[128];
    TF_CHECK(bench_parse_thread_list("1,2,x", &cfg, err, sizeof err) == EINVAL,
             "invalid thread list rejected");
    cfg.thread_counts[0] = 1;
    cfg.thread_counts[1] = 2;
    cfg.thread_count_n = 2;
    bench_result_t *res = calloc(1, sizeof *res);
    int brc = bench_run(&cfg, res);
    TF_CHECK(brc == 0 && res->count > 10, "benchmark produced %d rows", res->count);
    int unverified = 0, nonpositive = 0;
    for (int i = 0; i < res->count; i++) {
        if (!res->rows[i].verified)
            unverified++;
        if (!(res->rows[i].mean_ms >= 0) || res->rows[i].runs != 2)
            nonpositive++;
    }
    TF_CHECK(unverified == 0, "every concurrent benchmark result verified");
    TF_CHECK(nonpositive == 0, "every row has 2 measured runs and a valid mean");
    TF_CHECK(bench_write_csv(res, "tests/tmp_bench.csv") == 0, "CSV export works");
    remove("tests/tmp_bench.csv");
    free(res);
}

#if TS_HAVE_FORK
#include <sys/stat.h>
#include <unistd.h>
static void test_fifo(void)
{
    char path[80], err[128];
    snprintf(path, sizeof path, "tests/tmp_fifo_%ld", ts_process_id());
    if (mkfifo(path, 0600) != 0) {
        TF_CHECK(false, "create FIFO fixture");
        return;
    }
    ts_text_stats_t stats;
    TF_CHECK(ts_file_analyze(path, &stats, NULL, err, sizeof err) == EINVAL,
             "FIFO without a writer returns immediately");
    unlink(path);
}
#endif

int main(void)
{
    tf_begin("test_application", 180);
#if TS_HAVE_FORK
    test_fifo();
#else
    puts("  [SKIP] FIFO fixture requires POSIX mkfifo");
#endif
    test_task_results();
    test_task_validation_and_limits();
    test_task_stress();
    test_shell();
    test_modules_and_options();
    test_benchmark();
    return tf_end();
}
