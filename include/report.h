
#ifndef TS_REPORT_H
#define TS_REPORT_H

#include "common.h"

typedef enum {
    RPT_TEXT = 0,    
    RPT_HEADER,      
    RPT_KV,          
    RPT_GOOD,        
    RPT_BAD,         
    RPT_WARN,        
    RPT_NOTE,        
    RPT_TABLE_HEAD,  
    RPT_TABLE_ROW,   
    RPT_BLANK
} ts_rpt_style_t;

typedef struct {
    ts_rpt_style_t style;
    char           key[TS_REPORT_KEY_LEN];
    char           text[TS_REPORT_TEXT_LEN];
} ts_report_line_t;

typedef struct {
    char             title[80];
    int              count;
    int              checks_passed;
    int              checks_failed;
    bool             truncated;
    ts_report_line_t lines[TS_REPORT_MAX_LINES];
} ts_report_t;

void report_init(ts_report_t *rep, const char *title);
void report_header(ts_report_t *rep, const char *fmt, ...) TS_PRINTF_LIKE(2, 3);
void report_kv(ts_report_t *rep, const char *key, const char *fmt, ...) TS_PRINTF_LIKE(3, 4);
void report_line(ts_report_t *rep, ts_rpt_style_t style, const char *fmt, ...)
    TS_PRINTF_LIKE(3, 4);
void report_check(ts_report_t *rep, bool ok, const char *fmt, ...) TS_PRINTF_LIKE(3, 4);
void report_blank(ts_report_t *rep);
void report_print(const ts_report_t *rep, FILE *out);

#endif 
