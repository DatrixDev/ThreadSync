/*
 * options.h - Minimal "--key value" command line option parser.
 *
 * Accepted forms: --key value, --key=value and bare flags (--quick), which
 * receive the value "1". Every option must be consumed by the command that
 * runs; leftovers are reported as errors instead of being silently ignored.
 */
#ifndef TS_OPTIONS_H
#define TS_OPTIONS_H

#include "common.h"

#define TS_OPT_MAX        32
#define TS_OPT_KEY_LEN    32
#define TS_OPT_VALUE_LEN  256
#define TS_OPT_MAX_POS    16

typedef struct {
    char key[TS_OPT_KEY_LEN];
    char value[TS_OPT_VALUE_LEN];
    bool used;
} ts_option_t;

typedef struct {
    ts_option_t items[TS_OPT_MAX];
    int         count;
    const char *positional[TS_OPT_MAX_POS];
    int         positional_count;
} ts_options_t;

int         options_parse(int argc, char **argv, int first, ts_options_t *out,
                          char *err, size_t errlen);
const char *options_get(ts_options_t *opts, const char *key);
bool        options_flag(ts_options_t *opts, const char *key);
int         options_get_long(ts_options_t *opts, const char *key, long min, long max,
                             long *value, char *err, size_t errlen);
int         options_check_unused(const ts_options_t *opts, char *err, size_t errlen);

#endif /* TS_OPTIONS_H */
