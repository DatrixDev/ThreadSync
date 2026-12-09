/*
 * strutil.c - String and number helpers with strict input validation.
 */
#include "common.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>

size_t ts_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size > 0) {
        size_t n = len < size - 1 ? len : size - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

/* Parses a base-10 integer. Rejects empty strings, trailing garbage and
 * values outside [min, max]. Returns 0, EINVAL or ERANGE. */
int ts_parse_long(const char *text, long min, long max, long *out)
{
    if (text == NULL || out == NULL)
        return EINVAL;
    while (isspace((unsigned char)*text))
        text++;
    if (*text == '\0')
        return EINVAL;

    errno = 0;
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (errno == ERANGE)
        return ERANGE;
    if (end == text)
        return EINVAL;
    while (isspace((unsigned char)*end))
        end++;
    if (*end != '\0')
        return EINVAL;
    if (value < min || value > max)
        return ERANGE;
    *out = value;
    return 0;
}

int ts_parse_u64(const char *text, uint64_t min, uint64_t max, uint64_t *out)
{
    if (text == NULL || out == NULL)
        return EINVAL;
    while (isspace((unsigned char)*text))
        text++;
    if (*text == '\0' || *text == '-' || *text == '+')
        return EINVAL;

    errno = 0;
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno == ERANGE)
        return ERANGE;
    if (end == text)
        return EINVAL;
    while (isspace((unsigned char)*end))
        end++;
    if (*end != '\0')
        return EINVAL;
    if ((uint64_t)value < min || (uint64_t)value > max)
        return ERANGE;
    *out = (uint64_t)value;
    return 0;
}

char *ts_trim(char *text)
{
    if (text == NULL)
        return NULL;
    while (isspace((unsigned char)*text))
        text++;
    size_t len = strlen(text);
    while (len > 0 && isspace((unsigned char)text[len - 1]))
        text[--len] = '\0';
    return text;
}

void ts_format_duration(uint64_t ns, char *buf, size_t len)
{
    if (ns < 1000ULL)
        snprintf(buf, len, "%llu ns", (unsigned long long)ns);
    else if (ns < 1000000ULL)
        snprintf(buf, len, "%.2f us", (double)ns / 1e3);
    else if (ns < 1000000000ULL)
        snprintf(buf, len, "%.3f ms", (double)ns / 1e6);
    else
        snprintf(buf, len, "%.3f s", (double)ns / 1e9);
}

void ts_format_count(uint64_t value, char *buf, size_t len)
{
    char digits[32];
    snprintf(digits, sizeof digits, "%llu", (unsigned long long)value);
    size_t n = strlen(digits);
    char tmp[48];
    size_t j = 0;
    for (size_t i = 0; i < n && j + 2 < sizeof tmp; i++) {
        if (i > 0 && (n - i) % 3 == 0)
            tmp[j++] = ',';
        tmp[j++] = digits[i];
    }
    tmp[j] = '\0';
    ts_strlcpy(buf, tmp, len);
}

/* Splits a line in place into whitespace separated arguments. Double quotes
 * group words ("hello world"). Returns the number of arguments, or -1 when
 * the line holds more than max_args arguments. */
int ts_split_args(char *line, char **argv, int max_args)
{
    int argc = 0;
    char *p = line;
    while (*p != '\0' && argc < max_args) {
        while (isspace((unsigned char)*p))
            p++;
        if (*p == '\0')
            break;
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p != '\0' && *p != '"')
                p++;
        } else {
            argv[argc++] = p;
            while (*p != '\0' && !isspace((unsigned char)*p))
                p++;
        }
        if (*p != '\0')
            *p++ = '\0';
    }
    while (isspace((unsigned char)*p))
        p++;
    return *p == '\0' ? argc : -1; /* -1: more arguments than max_args */
}

bool ts_str_ieq(const char *a, const char *b)
{
    if (a == NULL || b == NULL)
        return false;
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}
