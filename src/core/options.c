/*
 * options.c - "--key value" command line parser (see options.h).
 */
#include "options.h"

int options_parse(int argc, char **argv, int first, ts_options_t *out, char *err,
                  size_t errlen)
{
    memset(out, 0, sizeof *out);
    for (int i = first; i < argc; i++) {
        const char *arg = argv[i];
        if (strncmp(arg, "--", 2) == 0 && arg[2] != '\0') {
            if (out->count >= TS_OPT_MAX) {
                snprintf(err, errlen, "Quá nhiều tùy chọn");
                return EINVAL;
            }
            ts_option_t *opt = &out->items[out->count];
            const char *key = arg + 2;
            const char *eq = strchr(key, '=');
            size_t key_len = eq != NULL ? (size_t)(eq - key) : strlen(key);
            if (key_len == 0 || key_len >= sizeof opt->key) {
                snprintf(err, errlen, "Tùy chọn '%s' không hợp lệ", arg);
                return EINVAL;
            }
            memcpy(opt->key, key, key_len);
            opt->key[key_len] = '\0';
            const char *value = "1";
            if (eq != NULL) {
                value = eq + 1;
            } else if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) != 0) {
                value = argv[++i];
            }
            if (strlen(value) >= sizeof opt->value) {
                snprintf(err, errlen, "Giá trị của --%s quá dài", opt->key);
                return EINVAL;
            }
            for (int k = 0; k < out->count; k++) {
                if (strcmp(out->items[k].key, opt->key) == 0) {
                    snprintf(err, errlen, "Tùy chọn --%s xuất hiện hai lần", opt->key);
                    return EINVAL;
                }
            }
            ts_strlcpy(opt->value, value, sizeof opt->value);
            out->count++;
        } else {
            if (out->positional_count >= TS_OPT_MAX_POS) {
                snprintf(err, errlen, "Quá nhiều đối số");
                return EINVAL;
            }
            out->positional[out->positional_count++] = arg;
        }
    }
    return 0;
}

static ts_option_t *find(ts_options_t *opts, const char *key)
{
    for (int i = 0; i < opts->count; i++) {
        if (strcmp(opts->items[i].key, key) == 0)
            return &opts->items[i];
    }
    return NULL;
}

const char *options_get(ts_options_t *opts, const char *key)
{
    ts_option_t *opt = find(opts, key);
    if (opt == NULL)
        return NULL;
    opt->used = true;
    return opt->value;
}

bool options_flag(ts_options_t *opts, const char *key)
{
    const char *v = options_get(opts, key);
    if (v == NULL)
        return false;
    return strcmp(v, "0") != 0 && !ts_str_ieq(v, "no") && !ts_str_ieq(v, "false");
}

int options_get_long(ts_options_t *opts, const char *key, long min, long max, long *value,
                     char *err, size_t errlen)
{
    const char *text = options_get(opts, key);
    if (text == NULL)
        return 0; /* keep default */
    int rc = ts_parse_long(text, min, max, value);
    if (rc != 0)
        snprintf(err, errlen, "--%s cần số nguyên trong [%ld, %ld], đã nhận '%s'", key, min, max,
                 text);
    return rc;
}

int options_check_unused(const ts_options_t *opts, char *err, size_t errlen)
{
    for (int i = 0; i < opts->count; i++) {
        if (!opts->items[i].used) {
            snprintf(err, errlen, "Tùy chọn --%s không hợp lệ", opts->items[i].key);
            return EINVAL;
        }
    }
    return 0;
}
