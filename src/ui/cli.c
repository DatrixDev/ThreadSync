/*
 * cli.c - Command line interface (no curses required).
 *
 *   threadsync list                         list modules and parameters
 *   threadsync run <module> [--key value]   run one module, print its report
 *   threadsync tasks [--workers N ...] [--script FILE]
 *   threadsync benchmark [--quick|--full] [--runs N] [--threads 1,2,4]
 *                        [--suites all|compute|sync|pool|prodcons] [--csv FILE|--no-csv]
 *   threadsync sysinfo | logs [--lines N] [--level L]
 *   threadsync help [module]
 *   threadsync --cli                        interactive numbered menu
 *
 * Exit status of `run`: 0 = all self-checks passed, 1 = a self-check failed,
 * 2 = invalid usage, 3 = runtime error.
 */
#include "cli.h"

#include "benchmark.h"
#include "logger.h"
#include "modules.h"
#include "options.h"
#include "platform.h"
#include "report.h"
#include "runtime.h"
#include "task_manager.h"
#include "task_shell.h"

#include <stdlib.h>

#define MOD "CLI"

enum { EXIT_OK = 0, EXIT_CHECK_FAILED = 1, EXIT_USAGE = 2, EXIT_RUNTIME = 3 };

void cli_print_usage(void)
{
    printf("ThreadSync %s - Threading and Synchronization on NetBSD\n\n", TS_APP_VERSION);
    printf("Usage: threadsync [global options] [command] [command options]\n\n");
    printf("Commands:\n");
    printf("  (none)                 curses TUI when stdout is a terminal, else the menu\n");
    printf("  list                   list the 14 modules and their parameters\n");
    printf("  run <module> [--k v]   run one module (number or name) and print its report\n");
    printf("  tasks [--workers N] [--queue N] [--io_limit N] [--max_tasks N] [--script FILE]\n");
    printf("                         Concurrent Task Processing System shell\n");
    printf("  benchmark [--quick|--full] [--runs N] [--threads 1,2,4,8]\n");
    printf("            [--suites all|compute|sync|pool|prodcons] [--csv FILE | --no-csv]\n");
    printf("  sysinfo                system information and POSIX checks\n");
    printf("  logs [--lines N] [--level debug|info|warn|error]\n");
    printf("  help [module]          this text, or the parameters of one module\n\n");
    printf("Global options:\n");
    printf("  --cli                  interactive numbered menu (no curses)\n");
    printf("  --tui                  force the curses interface\n");
    printf("  --log-level LEVEL      file log level (default info)\n");
    printf("  --verbose | --quiet    console log level debug | off (CLI only)\n");
    printf("  --version | --help\n\n");
    printf("Examples:\n");
    printf("  threadsync run race --mode compare --threads 8\n");
    printf("  threadsync run deadlock --strategy detect\n");
    printf("  threadsync tasks --workers 4 --script examples/tasks_demo.txt\n");
    printf("  threadsync benchmark --quick --threads 1,2,4\n");
}

static void print_module_help(const ts_module_t *m)
{
    printf("%d. %s (%s)\n", m->number, m->title, m->key);
    for (const char *const *d = m->description; d != NULL && *d != NULL; d++)
        printf("   %s\n", *d);
    if (m->param_count == 0) {
        printf("   (no parameters)\n");
        return;
    }
    printf("   Parameters:\n");
    for (int i = 0; i < m->param_count; i++) {
        const ts_param_def_t *p = &m->params[i];
        char range[200];
        if (p->kind == TS_PARAM_CHOICE) {
            range[0] = '\0';
            for (int c = 0; c < p->choice_count; c++) {
                strncat(range, p->choices[c], sizeof range - strlen(range) - 1);
                if (c + 1 < p->choice_count)
                    strncat(range, "|", sizeof range - strlen(range) - 1);
            }
        } else if (p->kind == TS_PARAM_BOOL) {
            snprintf(range, sizeof range, "yes|no");
        } else {
            snprintf(range, sizeof range, "%ld..%ld", p->min, p->max);
        }
        ts_param_values_t def;
        char dv[48];
        modules_default_values(m, &def);
        modules_format_value(m, i, &def, dv, sizeof dv);
        printf("     --%-12s %-28s [%s] default %s\n", p->key, p->label, range, dv);
        if (p->help != NULL && p->help[0] != '\0')
            printf("     %-14s %s\n", "", p->help);
    }
}

static int cmd_list(void)
{
    int n;
    const ts_module_t *mods = modules_all(&n);
    printf("ThreadSync modules (run with: threadsync run <number|name> [--param value]):\n\n");
    for (int i = 0; i < n; i++)
        printf("  %2d  %-10s %-36s %s\n", mods[i].number, mods[i].key, mods[i].title,
               mods[i].summary);
    printf("\nUse 'threadsync help <module>' to see the parameters of a module.\n");
    return EXIT_OK;
}

static int run_and_print(const ts_module_t *m, const ts_param_values_t *values)
{
    ts_report_t *rep = calloc(1, sizeof *rep);
    if (rep == NULL)
        return EXIT_RUNTIME;
    printf("Running %d. %s ... (Ctrl+C cancels safely)\n", m->number, m->title);
    fflush(stdout);
    int rc = modules_execute(m, values, rep);
    report_print(rep, stdout);
    fflush(stdout);
    free(rep);
    if (rc == 0)
        return EXIT_OK;
    return rc == 1 ? EXIT_CHECK_FAILED : EXIT_RUNTIME;
}

static int cmd_run(int argc, char **argv, int first)
{
    char err[200];
    ts_options_t opts;
    if (first >= argc) {
        fprintf(stderr, "usage: threadsync run <module> [--param value ...]\n");
        return EXIT_USAGE;
    }
    const ts_module_t *m = modules_find(argv[first]);
    if (m == NULL) {
        fprintf(stderr, "unknown module '%s' (see 'threadsync list')\n", argv[first]);
        return EXIT_USAGE;
    }
    if (options_parse(argc, argv, first + 1, &opts, err, sizeof err) != 0 ||
        opts.positional_count > 0) {
        fprintf(stderr, "%s\n", opts.positional_count > 0 ? "unexpected argument" : err);
        return EXIT_USAGE;
    }
    ts_param_values_t values;
    if (modules_values_from_options(m, &opts, &values, err, sizeof err) != 0) {
        fprintf(stderr, "%s\n(see 'threadsync help %s')\n", err, m->key);
        return EXIT_USAGE;
    }
    return run_and_print(m, &values);
}

static void stdout_line(void *ctx, const char *line)
{
    TS_UNUSED(ctx);
    puts(line);
}

static int task_config_from_options(ts_options_t *opts, taskmgr_config_t *cfg, char *err,
                                    size_t errlen)
{
    long v;
    taskmgr_default_config(cfg);
    if (options_get(opts, "workers") != NULL) {
        if (options_get_long(opts, "workers", 1, TS_POOL_MAX_WORKERS, &v, err, errlen) != 0)
            return EINVAL;
        cfg->workers = (int)v;
    }
    if (options_get(opts, "queue") != NULL) {
        if (options_get_long(opts, "queue", 1, 4096, &v, err, errlen) != 0)
            return EINVAL;
        cfg->queue_capacity = (int)v;
    }
    if (options_get(opts, "io_limit") != NULL) {
        if (options_get_long(opts, "io_limit", 1, 64, &v, err, errlen) != 0)
            return EINVAL;
        cfg->io_limit = (int)v;
    }
    if (options_get(opts, "max_tasks") != NULL) {
        if (options_get_long(opts, "max_tasks", 1, TS_TASK_ABS_MAX, &v, err, errlen) != 0)
            return EINVAL;
        cfg->max_tasks = (size_t)v;
    }
    return taskmgr_validate_config(cfg, err, errlen);
}

static int task_session(const taskmgr_config_t *cfg, const char *script)
{
    taskmgr_t *tm = NULL;
    int rc = taskmgr_create(&tm, cfg);
    if (rc != 0) {
        fprintf(stderr, "cannot start the task system (error %d)\n", rc);
        return EXIT_RUNTIME;
    }
    printf("Task system: %d workers, queue %d, I/O limit %d, registry %zu tasks\n", cfg->workers,
           cfg->queue_capacity, cfg->io_limit, cfg->max_tasks);
    int status = EXIT_OK;
    if (script != NULL) {
        int errors = tshell_run_script(tm, script, stdout_line, NULL);
        if (errors < 0)
            status = EXIT_USAGE;
        else if (errors > 0) {
            printf("script finished with %d failing command(s)\n", errors);
            status = EXIT_CHECK_FAILED;
        }
    } else {
        tshell_interactive(tm);
    }
    printf("Shutting down: finishing accepted tasks...\n");
    taskmgr_drain(tm);
    taskmgr_stats_t st;
    taskmgr_get_stats(tm, &st);
    printf("Final: %llu submitted, %llu completed, %llu failed, %llu cancelled\n",
           (unsigned long long)st.submitted, (unsigned long long)st.completed,
           (unsigned long long)st.failed, (unsigned long long)st.cancelled);
    taskmgr_destroy(tm);
    return status;
}

static int cmd_tasks(int argc, char **argv, int first)
{
    char err[200];
    ts_options_t opts;
    taskmgr_config_t cfg;
    if (options_parse(argc, argv, first, &opts, err, sizeof err) != 0 ||
        opts.positional_count > 0) {
        fprintf(stderr, "%s\n", opts.positional_count > 0 ? "unexpected argument" : err);
        return EXIT_USAGE;
    }
    const char *script = options_get(&opts, "script");
    if (task_config_from_options(&opts, &cfg, err, sizeof err) != 0 ||
        options_check_unused(&opts, err, sizeof err) != 0) {
        fprintf(stderr, "%s\n", err);
        return EXIT_USAGE;
    }
    return task_session(&cfg, script);
}

static int cmd_benchmark(int argc, char **argv, int first)
{
    char err[200];
    ts_options_t opts;
    bench_config_t cfg;
    long v;
    if (options_parse(argc, argv, first, &opts, err, sizeof err) != 0 ||
        opts.positional_count > 0) {
        fprintf(stderr, "%s\n", opts.positional_count > 0 ? "unexpected argument" : err);
        return EXIT_USAGE;
    }
    bool full = options_flag(&opts, "full");
    bool quick = options_flag(&opts, "quick");
    if (full && quick) {
        fprintf(stderr, "--quick and --full are exclusive\n");
        return EXIT_USAGE;
    }
    bench_default_config(&cfg, !full);
    if (options_get(&opts, "runs") != NULL) {
        if (options_get_long(&opts, "runs", 1, 50, &v, err, sizeof err) != 0)
            goto usage;
        cfg.runs = (int)v;
    }
    if (options_get(&opts, "warmup") != NULL) {
        if (options_get_long(&opts, "warmup", 0, 5, &v, err, sizeof err) != 0)
            goto usage;
        cfg.warmup = (int)v;
    }
    const char *threads = options_get(&opts, "threads");
    if (threads != NULL && bench_parse_thread_list(threads, &cfg, err, sizeof err) != 0)
        goto usage;
    const char *suites = options_get(&opts, "suites");
    if (suites != NULL) {
        static const struct {
            const char *name;
            unsigned    bits;
        } S[] = { { "all", BENCH_SUITE_ALL }, { "compute", BENCH_SUITE_COMPUTE },
                  { "sync", BENCH_SUITE_SYNC }, { "pool", BENCH_SUITE_POOL },
                  { "prodcons", BENCH_SUITE_PRODCONS } };
        char buf[128];
        cfg.suites = 0;
        ts_strlcpy(buf, suites, sizeof buf);
        for (char *tok = buf, *next; tok != NULL; tok = next) {
            next = strchr(tok, ',');
            if (next != NULL)
                *next++ = '\0';
            unsigned bits = 0;
            for (size_t i = 0; i < TS_ARRAY_LEN(S); i++)
                if (ts_str_ieq(ts_trim(tok), S[i].name))
                    bits = S[i].bits;
            if (bits == 0) {
                snprintf(err, sizeof err, "unknown suite '%s'", tok);
                goto usage;
            }
            cfg.suites |= bits;
        }
    }
    const char *csv = options_get(&opts, "csv");
    if (csv != NULL && strcmp(csv, "1") != 0)
        ts_strlcpy(cfg.csv_path, csv, sizeof cfg.csv_path);
    if (options_flag(&opts, "no-csv"))
        cfg.write_csv = false;
    if (options_check_unused(&opts, err, sizeof err) != 0 ||
        bench_validate(&cfg, err, sizeof err) != 0)
        goto usage;

    bench_result_t *res = calloc(1, sizeof *res);
    ts_report_t *rep = calloc(1, sizeof *rep);
    if (res == NULL || rep == NULL) {
        free(res);
        free(rep);
        return EXIT_RUNTIME;
    }
    printf("Running benchmark (%s preset, %d runs + %d warm-up); this may take a while, "
           "Ctrl+C stops it...\n", full ? "full" : "quick", cfg.runs, cfg.warmup);
    fflush(stdout);
    ts_clear_cancel();
    int rc = bench_run(&cfg, res);
    report_init(rep, "12. Performance Benchmark");
    if (rc == 0)
        bench_report(&cfg, res, rep);
    report_print(rep, stdout);
    int status = rc != 0 ? EXIT_RUNTIME : (rep->checks_failed > 0 ? EXIT_CHECK_FAILED : EXIT_OK);
    free(res);
    free(rep);
    return status;
usage:
    fprintf(stderr, "%s\n", err);
    return EXIT_USAGE;
}

int cli_dispatch(int argc, char **argv, int first)
{
    const char *cmd = argv[first];
    if (ts_str_ieq(cmd, "list"))
        return cmd_list();
    if (ts_str_ieq(cmd, "run"))
        return cmd_run(argc, argv, first + 1);
    if (ts_str_ieq(cmd, "tasks"))
        return cmd_tasks(argc, argv, first + 1);
    if (ts_str_ieq(cmd, "benchmark") || ts_str_ieq(cmd, "bench"))
        return cmd_benchmark(argc, argv, first + 1);
    if (ts_str_ieq(cmd, "sysinfo") || ts_str_ieq(cmd, "logs")) {
        /* same as `run sysinfo` / `run logs`: the module keys match the command */
        return cmd_run(argc, argv, first);
    }
    if (ts_str_ieq(cmd, "help")) {
        if (first + 1 < argc) {
            const ts_module_t *m = modules_find(argv[first + 1]);
            if (m == NULL) {
                fprintf(stderr, "unknown module '%s'\n", argv[first + 1]);
                return EXIT_USAGE;
            }
            print_module_help(m);
            return EXIT_OK;
        }
        cli_print_usage();
        return EXIT_OK;
    }
    fprintf(stderr, "unknown command '%s'\n\n", cmd);
    cli_print_usage();
    return EXIT_USAGE;
}

/* ---------------- interactive numbered menu ---------------- */

/* Reads one line; returns false on EOF or Ctrl+C. */
static bool read_line(const char *prompt, char *buf, size_t len)
{
    for (;;) {
        if (runtime_interrupted())
            return false;
        fputs(prompt, stdout);
        fflush(stdout);
        if (fgets(buf, (int)len, stdin) == NULL) {
            if (ferror(stdin) && errno == EINTR && !runtime_interrupted()) {
                clearerr(stdin);
                continue;
            }
            return false;
        }
        if (strchr(buf, '\n') == NULL && !feof(stdin)) {
            int c;
            while ((c = getchar()) != '\n' && c != EOF) {
            }
            printf("input too long\n");
            continue;
        }
        buf[strcspn(buf, "\r\n")] = '\0';
        return true;
    }
}

static bool edit_params(const ts_module_t *m, ts_param_values_t *values)
{
    char line[128], err[200], cur[48];
    for (int i = 0; i < m->param_count; i++) {
        for (;;) {
            char prompt[160];
            modules_format_value(m, i, values, cur, sizeof cur);
            snprintf(prompt, sizeof prompt, "  %-30s [%s]: ", m->params[i].label, cur);
            if (!read_line(prompt, line, sizeof line))
                return false;
            char *t = ts_trim(line);
            if (t[0] == '\0')
                break; /* keep the current value */
            if (modules_set_value_text(m, i, t, values, err, sizeof err) == 0)
                break;
            printf("  %s\n", err);
        }
    }
    return true;
}

static void menu_task_system(const ts_param_values_t *values)
{
    taskmgr_config_t cfg = { (int)values->v[0], (int)values->v[1], (int)values->v[2],
                             (size_t)values->v[3] };
    task_session(&cfg, NULL);
}

int cli_interactive_menu(void)
{
    char line[64];
    int n;
    const ts_module_t *mods = modules_all(&n);
    for (;;) {
        printf("\n==== ThreadSync %s - Threading and Synchronization on NetBSD ====\n",
               TS_APP_VERSION);
        for (int i = 0; i < n; i++)
            printf("  %2d. %-36s %s\n", mods[i].number, mods[i].title, mods[i].summary);
        printf("   0. Exit\n");
        if (!read_line("Select a module: ", line, sizeof line))
            break;
        char *t = ts_trim(line);
        if (t[0] == '\0')
            continue;
        if (strcmp(t, "0") == 0 || ts_str_ieq(t, "q") || ts_str_ieq(t, "quit"))
            break;
        const ts_module_t *m = modules_find(t);
        if (m == NULL) {
            printf("invalid choice '%s'\n", t);
            continue;
        }
        ts_param_values_t values;
        modules_default_values(m, &values);
        print_module_help(m);
        if (m->param_count > 0) {
            if (!read_line("Run with defaults? [Y/n/e=edit]: ", line, sizeof line))
                break;
            t = ts_trim(line);
            if (ts_str_ieq(t, "n"))
                continue;
            if (ts_str_ieq(t, "e") && !edit_params(m, &values))
                break;
        }
        if (m->kind == TS_MODULE_TASK_SYSTEM) {
            if (!read_line("Interactive shell (s) or automatic demo (d)? [s]: ", line,
                           sizeof line))
                break;
            if (!ts_str_ieq(ts_trim(line), "d")) {
                menu_task_system(&values);
                if (runtime_interrupted())
                    runtime_clear_interrupt();
                continue;
            }
        }
        run_and_print(m, &values);
        if (runtime_interrupted()) {
            printf("(run cancelled with Ctrl+C - back to the menu)\n");
            runtime_clear_interrupt();
        }
        if (!read_line("Press Enter to return to the menu...", line, sizeof line))
            break;
    }
    printf("Bye.\n");
    return EXIT_OK;
}
