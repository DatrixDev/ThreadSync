/*
 * modules.h - Registry of the functional modules.
 *
 * Each module is described once (number, key, title, explanation, parameter
 * table with validated ranges, run function). Both front-ends (CLI and TUI)
 * are generic over this table: they build parameter forms / option parsing
 * from it and call module->run(), which executes the real demo and fills a
 * report. This keeps the UI layer free of module-specific logic.
 */
#ifndef TS_MODULES_H
#define TS_MODULES_H

#include "common.h"
#include "options.h"
#include "report.h"

typedef enum {
    TS_PARAM_INT = 0,
    TS_PARAM_CHOICE,
    TS_PARAM_BOOL
} ts_param_kind_t;

typedef struct {
    const char        *key;          /* CLI option name: --key value */
    const char        *label;
    ts_param_kind_t    kind;
    long               min;
    long               max;
    long               def;
    long               step;         /* TUI left/right increment    */
    const char *const *choices;      /* TS_PARAM_CHOICE only        */
    int                choice_count;
    const char        *help;
} ts_param_def_t;

typedef struct {
    long v[TS_MAX_PARAMS];
} ts_param_values_t;

typedef enum {
    TS_MODULE_GENERIC = 0,     /* parameters -> run -> report       */
    TS_MODULE_TASK_SYSTEM,     /* interactive (dashboard / shell)   */
    TS_MODULE_LOGS             /* log viewer                        */
} ts_module_kind_t;

typedef struct {
    int                   number;
    const char           *key;
    const char           *title;
    const char           *summary;
    const char *const    *description;   /* NULL terminated lines */
    ts_module_kind_t      kind;
    const ts_param_def_t *params;
    int                   param_count;
    int (*run)(const ts_param_values_t *values, ts_report_t *report);
} ts_module_t;

const ts_module_t *modules_all(int *count);
const ts_module_t *modules_find(const char *name_or_number);
void modules_default_values(const ts_module_t *mod, ts_param_values_t *values);
int  modules_param_index(const ts_module_t *mod, const char *key);
int  modules_set_value_text(const ts_module_t *mod, int index, const char *text,
                            ts_param_values_t *values, char *err, size_t errlen);
void modules_format_value(const ts_module_t *mod, int index, const ts_param_values_t *values,
                          char *buf, size_t len);
int  modules_values_from_options(const ts_module_t *mod, ts_options_t *opts,
                                 ts_param_values_t *values, char *err, size_t errlen);
/*
 * Runs a module: resets the monitor, logs start/end and calls mod->run().
 * Returns 0 when the run finished and all self-checks passed, 1 when a
 * self-check failed, or a positive errno value on error.
 */
int  modules_execute(const ts_module_t *mod, const ts_param_values_t *values, ts_report_t *rep);

/* Task system defaults shared by the CLI shell and the TUI dashboard. */
extern const ts_param_def_t TS_TASK_SYSTEM_PARAMS[];
extern const int            TS_TASK_SYSTEM_PARAM_COUNT;

#endif /* TS_MODULES_H */
