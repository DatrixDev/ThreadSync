/*
 * report.h - Structured result report produced by every module.
 *
 * Modules fill a ts_report_t from their real measured results. The CLI prints
 * it as aligned text and the TUI renders it with colours, so both front-ends
 * always show exactly the same data.
 */
#ifndef TS_REPORT_H
#define TS_REPORT_H

#include "common.h"

typedef enum {
    RPT_TEXT = 0,    /* plain paragraph                          */
    RPT_HEADER,      /* section header                           */
    RPT_KV,          /* key : value                              */
    RPT_GOOD,        /* successful self-check  ([PASS] ...)      */
    RPT_BAD,         /* failed self-check      ([FAIL] ...)      */
    RPT_WARN,        /* warning / expected anomaly (race, ...)   */
    RPT_NOTE,        /* explanation for students                 */
    RPT_TABLE_HEAD,  /* pre-formatted table header row           */
    RPT_TABLE_ROW,   /* pre-formatted table row                  */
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

#endif /* TS_REPORT_H */
