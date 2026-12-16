
#ifndef TS_RACE_CONDITION_H
#define TS_RACE_CONDITION_H

#include "common.h"
#include "report.h"

typedef enum {
    RACE_COUNTER = 0,    
    RACE_INVENTORY,      
    RACE_BANK            
} race_scenario_t;

typedef enum {
    RACE_MODE_COMPARE = 0,  
    RACE_MODE_LOADSTORE,    
    RACE_MODE_MUTEX,        
    RACE_MODE_ATOMIC,       
    RACE_MODE_UNSAFE_UB     
} race_mode_t;

typedef struct {
    race_scenario_t scenario;
    race_mode_t     mode;
    int             threads;
    long            iterations;   
    int             yield_every;  
                                  
} race_config_t;

typedef struct {
    race_mode_t mode;
    long long   expected;      
    long long   actual;        
    long long   lost;          
    double      error_rate;    
    double      elapsed_ms;
    long long   initial;       
    long long   successful_ops;
    bool        consistent;
} race_run_t;

typedef struct {
    race_scenario_t scenario;
    int             count;
    race_run_t      runs[4];
    bool            cancelled;
} race_result_t;

void race_default_config(race_config_t *cfg);
int  race_validate(const race_config_t *cfg, char *err, size_t errlen);
int  race_run(const race_config_t *cfg, race_result_t *res);
void race_report(const race_config_t *cfg, const race_result_t *res, ts_report_t *rep);
const char *race_mode_name(race_mode_t mode);
const char *race_scenario_name(race_scenario_t scenario);


long long race_unsafe_counter(int threads, long iterations, int yield_every,
                              double *elapsed_ms);

#endif 
