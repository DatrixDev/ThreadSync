/*
 * main.c - ThreadSync entry point.
 *
 * Start-up order matters:
 *   1. the hidden "--internal-deadlock-child" mode (used by the isolated
 *      deadlock demo through fork + exec) is handled first, before any thread,
 *      logger or terminal state exists;
 *   2. directories, logger, signal handlers;
 *   3. a command (CLI), the numbered menu, or the curses TUI.
 * Every path returns through logger_shutdown(), after all threads joined.
 */
#include "cli.h"
#include "common.h"
#include "deadlock.h"
#include "logger.h"
#include "platform.h"
#include "runtime.h"
#include "tui.h"

#include <stdlib.h>
#include <locale.h>

#define MOD "Main"

static void print_version(void)
{
    printf("ThreadSync %s - Minh họa lập trình đa luồng và đồng bộ hóa trên NetBSD\nĐồ án Lập trình hệ thống VKU\n",
           TS_APP_VERSION);
    printf("Giao diện curses: %s\n", tui_compiled_in() ? "đã biên dịch" : "chưa biên dịch");
}

int main(int argc, char **argv)
{
    /* Curses interprets UTF-8 using LC_CTYPE. Keep numeric CSV output in C locale. */
    setlocale(LC_CTYPE, "");
    if (MB_CUR_MAX == 1)
        setlocale(LC_CTYPE, "en_US.UTF-8");
    runtime_init(argc, argv);

    if (argc == 3 && strcmp(argv[1], "--internal-deadlock-child") == 0) {
        long hold = 100;
        if (ts_parse_long(argv[2], 0, 2000, &hold) != 0)
            return 2;
        return dl_child_main((int)hold);
    }

    bool force_cli = false, force_tui = false;
    ts_log_level_t file_level = TS_LOG_INFO;
    ts_log_level_t console_level = TS_LOG_WARN;
    int first = 1;
    while (first < argc && strncmp(argv[first], "-", 1) == 0) {
        const char *a = argv[first];
        if (strcmp(a, "--cli") == 0) {
            force_cli = true;
        } else if (strcmp(a, "--tui") == 0) {
            force_tui = true;
        } else if (strcmp(a, "--verbose") == 0) {
            console_level = TS_LOG_DEBUG;
        } else if (strcmp(a, "--quiet") == 0) {
            console_level = TS_LOG_OFF;
        } else if (strcmp(a, "--log-level") == 0) {
            if (first + 1 >= argc || !logger_parse_level(argv[first + 1], &file_level)) {
                fprintf(stderr, "--log-level nhận debug, info, warn, error hoặc off\n");
                return 2;
            }
            first++;
        } else if (strcmp(a, "--version") == 0 || strcmp(a, "-V") == 0) {
            print_version();
            return 0;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            cli_print_usage();
            return 0;
        } else {
            fprintf(stderr, "Tùy chọn không hợp lệ '%s' (xem --help)\n", a);
            return 2;
        }
        first++;
    }
    if (force_cli && force_tui) {
        fprintf(stderr, "Chỉ chọn một trong hai tùy chọn --cli và --tui\n");
        return 2;
    }

    if (ts_ensure_dir("logs") != 0)
        fprintf(stderr, "Cảnh báo: không tạo được thư mục logs/\n");
    ts_ensure_dir(TS_RESULTS_DIR);
    int lrc = logger_init(TS_LOG_FILE);
    if (lrc != 0) {
        char eb[96];
        fprintf(stderr, "Không mở được %s (%s), chỉ ghi nhật ký vào bộ nhớ\n", TS_LOG_FILE,
                ts_strerror(lrc, eb, sizeof eb));
    }
    logger_set_thread_name("Main");
    logger_set_level(TS_LOG_SINK_MEMORY, TS_LOG_DEBUG); /* log viewer shows everything */
    logger_set_level(TS_LOG_SINK_FILE, file_level);
    logger_set_level(TS_LOG_SINK_CONSOLE, console_level);
    if (runtime_install_signal_handlers() != 0)
        LOG_WARN(MOD, "Không cài được bộ xử lý tín hiệu, Ctrl+C có thể dừng đột ngột");

    char os[128];
    ts_os_description(os, sizeof os);
    LOG_INFO(MOD, "ThreadSync %s chạy trên %s, %d CPU", TS_APP_VERSION, os, ts_cpu_count());

    int status;
    if (first < argc) {
        status = cli_dispatch(argc, argv, first);
    } else if (force_cli) {
        status = cli_interactive_menu();
    } else {
        bool tty = ts_stdout_is_tty() && ts_stdin_is_tty();
        bool use_tui = tui_compiled_in() && (force_tui || tty);
        status = 0;
        if (use_tui) {
            logger_set_level(TS_LOG_SINK_CONSOLE, TS_LOG_OFF); /* never write over curses */
            if (tui_run() != 0) {
                logger_set_level(TS_LOG_SINK_CONSOLE, console_level);
                fprintf(stderr, "Không mở được curses (TERM='%s'), chuyển sang trình đơn văn bản.\n",
                        getenv("TERM") ? getenv("TERM") : "");
                use_tui = false;
            }
        } else if (force_tui) {
            fprintf(stderr, "Bản này được biên dịch với TS_NO_CURSES, dùng trình đơn văn bản.\n");
        }
        if (!use_tui)
            status = cli_interactive_menu();
    }

    if (runtime_interrupted())
        LOG_INFO(MOD, "Đã dừng an toàn sau tín hiệu %d", runtime_last_signal());
    LOG_INFO(MOD, "ThreadSync kết thúc với mã %d", status);
    logger_shutdown();
    return status;
}
