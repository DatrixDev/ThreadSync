/*
 * report.c - Building and printing structured module reports.
 */
#include "report.h"

#include <stdarg.h>

void report_init(ts_report_t *rep, const char *title)
{
    memset(rep, 0, sizeof *rep);
    ts_strlcpy(rep->title, title != NULL ? title : "", sizeof rep->title);
}

static ts_report_line_t *next_line(ts_report_t *rep)
{
    if (rep->count >= TS_REPORT_MAX_LINES) {
        rep->truncated = true;
        return NULL;
    }
    ts_report_line_t *line = &rep->lines[rep->count++];
    memset(line, 0, sizeof *line);
    return line;
}

static void add_v(ts_report_t *rep, ts_rpt_style_t style, const char *key, const char *fmt,
                  va_list ap)
{
    ts_report_line_t *line = next_line(rep);
    if (line == NULL)
        return;
    line->style = style;
    if (key != NULL)
        ts_strlcpy(line->key, key, sizeof line->key);
    vsnprintf(line->text, sizeof line->text, fmt, ap);
}

void report_header(ts_report_t *rep, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    add_v(rep, RPT_HEADER, NULL, fmt, ap);
    va_end(ap);
}

void report_kv(ts_report_t *rep, const char *key, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    add_v(rep, RPT_KV, key, fmt, ap);
    va_end(ap);
}

void report_line(ts_report_t *rep, ts_rpt_style_t style, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    add_v(rep, style, NULL, fmt, ap);
    va_end(ap);
}

void report_check(ts_report_t *rep, bool ok, const char *fmt, ...)
{
    if (ok)
        rep->checks_passed++;
    else
        rep->checks_failed++;
    va_list ap;
    va_start(ap, fmt);
    add_v(rep, ok ? RPT_GOOD : RPT_BAD, NULL, fmt, ap);
    va_end(ap);
}

void report_blank(ts_report_t *rep)
{
    ts_report_line_t *line = next_line(rep);
    if (line != NULL)
        line->style = RPT_BLANK;
}

void report_print(const ts_report_t *rep, FILE *out)
{
    fprintf(out, "\n==================== %s ====================\n", rep->title);
    for (int i = 0; i < rep->count; i++) {
        const ts_report_line_t *l = &rep->lines[i];
        switch (l->style) {
        case RPT_HEADER:     fprintf(out, "\n-- %s --\n", l->text); break;
        case RPT_KV:         fprintf(out, "  %-30s : %s\n", l->key, l->text); break;
        case RPT_GOOD:       fprintf(out, "  [PASS] %s\n", l->text); break;
        case RPT_BAD:        fprintf(out, "  [FAIL] %s\n", l->text); break;
        case RPT_WARN:       fprintf(out, "  [WARN] %s\n", l->text); break;
        case RPT_NOTE:       fprintf(out, "  * %s\n", l->text); break;
        case RPT_TABLE_HEAD: fprintf(out, "  %s\n", l->text); break;
        case RPT_TABLE_ROW:  fprintf(out, "  %s\n", l->text); break;
        case RPT_BLANK:      fprintf(out, "\n"); break;
        case RPT_TEXT:
        default:             fprintf(out, "  %s\n", l->text); break;
        }
    }
    if (rep->truncated)
        fprintf(out, "  ... (report truncated)\n");
    fprintf(out, "\nSelf-checks: %d passed, %d failed\n", rep->checks_passed,
            rep->checks_failed);
    fflush(out);
}
