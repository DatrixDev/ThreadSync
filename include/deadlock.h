/*
 * deadlock.h - Module 9: Deadlock Detection and Prevention.
 *
 * N threads sit around a table of N resources (mutexes): thread i needs
 * resource i and resource (i+1) mod N - the four Coffman conditions (mutual
 * exclusion, hold and wait, no preemption, circular wait) can all hold.
 *
 * Every acquisition goes through a small resource registry that records which
 * thread HOLDS which resource and which resource each thread is WAITING for.
 * A watchdog thread builds the Wait-for Graph (T -> U when T waits for a
 * resource held by U) from that registry and searches it for a cycle.
 *
 * Strategies:
 *   DETECT   - a deadlock really forms; the watchdog detects the cycle and
 *              asks one victim to give up. The victim releases its own locks
 *              (a mutex is never unlocked by a non-owner, no pthread_cancel).
 *   ORDERING - resources are always locked in increasing index order.
 *   TRYLOCK  - second lock with pthread_mutex_trylock(); release and retry.
 *   TIMEOUT  - second lock with pthread_mutex_timedlock(); release and retry.
 *   PROCESS  - an unrecoverable deadlock with plain pthread_mutex_lock() is
 *              created inside an ISOLATED CHILD PROCESS (fork + exec); a
 *              watchdog in the parent kills it after a timeout.
 */
#ifndef TS_DEADLOCK_H
#define TS_DEADLOCK_H

#include "common.h"
#include "report.h"

#define DL_MAX_NODES TS_DL_MAX_THREADS

typedef enum {
    DL_DETECT = 0,
    DL_ORDERING,
    DL_TRYLOCK,
    DL_TIMEOUT,
    DL_PROCESS
} dl_strategy_t;

typedef struct {
    dl_strategy_t strategy;
    int           threads;      /* 2..DL_MAX_NODES                     */
    int           rounds;       /* times each thread needs both locks  */
    int           hold_ms;      /* time a lock is held                 */
    int           watchdog_ms;  /* PROCESS: kill the child after this  */
    int           timeout_ms;   /* TIMEOUT: pthread_mutex_timedlock    */
} dl_config_t;

/* ---- Wait-for Graph (pure functions, unit tested) ---- */
typedef struct {
    int           n;
    unsigned char edge[DL_MAX_NODES][DL_MAX_NODES];
} dl_wfg_t;

void dl_wfg_init(dl_wfg_t *g, int n);
void dl_wfg_add_edge(dl_wfg_t *g, int from, int to);
/* Depth-first search. Returns the cycle length (0 = no cycle). */
int  dl_wfg_find_cycle(const dl_wfg_t *g, int *cycle, int max_len);

typedef struct {
    dl_strategy_t strategy;
    int      threads;
    int      detections;          /* confirmed cycles                  */
    bool     deadlock_formed;
    int      cycle[DL_MAX_NODES];
    int      cycle_len;
    char     cycle_text[200];
    int      victims;
    uint64_t first_detect_ns;     /* time from start to first detection */
    long     rounds_completed;
    long     rounds_expected;
    long     retries;             /* TRYLOCK: EBUSY -> release -> retry */
    long     timeouts;            /* TIMEOUT: ETIMEDOUT                 */
    long     aborts;              /* DETECT: victim gave up             */
    uint64_t elapsed_ns;
    bool     completed_all;
    /* PROCESS strategy */
    bool     process_supported;
    bool     process_ran;
    bool     child_killed;
    int      child_exit_code;
    long     child_pid;
    int      child_lines;
    char     child_log[10][96];
    bool     cancelled;
} dl_result_t;

void dl_default_config(dl_config_t *cfg);
int  dl_validate(const dl_config_t *cfg, char *err, size_t errlen);
int  dl_run(const dl_config_t *cfg, dl_result_t *res);
void dl_report(const dl_config_t *cfg, const dl_result_t *res, ts_report_t *rep);
const char *dl_strategy_name(dl_strategy_t strategy);

/* Entry point of the isolated child process (--internal-deadlock-child). */
int dl_child_main(int hold_ms);

#endif /* TS_DEADLOCK_H */
