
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
    int           threads;      
    int           rounds;       
    int           hold_ms;      
    int           watchdog_ms;  
    int           timeout_ms;   
} dl_config_t;


typedef struct {
    int           n;
    unsigned char edge[DL_MAX_NODES][DL_MAX_NODES];
} dl_wfg_t;

void dl_wfg_init(dl_wfg_t *g, int n);
void dl_wfg_add_edge(dl_wfg_t *g, int from, int to);

int  dl_wfg_find_cycle(const dl_wfg_t *g, int *cycle, int max_len);

typedef struct {
    dl_strategy_t strategy;
    int      threads;
    int      detections;          
    bool     deadlock_formed;
    int      cycle[DL_MAX_NODES];
    int      cycle_len;
    char     cycle_text[200];
    int      victims;
    uint64_t first_detect_ns;     
    long     rounds_completed;
    long     rounds_expected;
    long     retries;             
    long     timeouts;            
    long     aborts;              
    uint64_t elapsed_ns;
    bool     completed_all;
    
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


int dl_child_main(int hold_ms);

#endif 
