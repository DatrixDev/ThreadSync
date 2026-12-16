
#ifndef TS_CONFIG_H
#define TS_CONFIG_H

#define TS_APP_NAME       "ThreadSync"
#define TS_APP_VERSION    "1.0.0"
#define TS_APP_FULL_NAME  "Implementation and Visualization of Threading and " \
                          "Synchronization Mechanisms on NetBSD"


#define TS_LOG_DIR            "logs"
#define TS_LOG_FILE           "logs/threadsync.log"
#define TS_RESULTS_DIR        "results"
#define TS_DATA_DIR           "data"
#define TS_LOG_ROTATE_BYTES   (4L * 1024L * 1024L)


#define TS_LOG_RING_CAPACITY  1024   
#define TS_LOG_MSG_LEN        160
#define TS_LOG_FLUSH_EVERY    32     


#define TS_MONITOR_MAX_THREADS 128
#define TS_NAME_LEN            24
#define TS_ROLE_LEN            32
#define TS_DETAIL_LEN          160
#define TS_MONITOR_MAX_GAUGES  8
#define TS_MONITOR_MAX_CELLS   64
#define TS_MONITOR_MAX_NOTES   10
#define TS_MONITOR_NOTE_LEN    96
#define TS_STATUS_LEN          96


#define TS_MAX_DEMO_THREADS    64
#define TS_MAX_RESOURCES       16
#define TS_DL_MAX_THREADS      8


#define TS_REPORT_MAX_LINES    320
#define TS_REPORT_TEXT_LEN     384
#define TS_REPORT_KEY_LEN      96


#define TS_MAX_PARAMS          10


#define TS_POOL_MAX_WORKERS    64
#define TS_POOL_MAX_QUEUE      65536
#define TS_TASK_DEFAULT_MAX    8192
#define TS_TASK_ABS_MAX        1000000
#define TS_TASK_TEXT_LEN       192
#define TS_TASK_RESULT_LEN     224
#define TS_TASK_ERROR_LEN      80
#define TS_TASK_MAX_RANGE      50000000ULL   
#define TS_TASK_MAX_BLOCK      (64ULL * 1024ULL * 1024ULL)


#define TS_BENCH_MAX_ROWS          192
#define TS_BENCH_MAX_THREAD_COUNTS 8


#define TS_TUI_MIN_COLS        80
#define TS_TUI_MIN_ROWS        24
#define TS_TUI_REFRESH_MS      100

#endif 
