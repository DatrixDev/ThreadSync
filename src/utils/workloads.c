/*
 * workloads.c - Real computational kernels (reentrant, thread-safe).
 */
#include "workloads.h"

#include "platform.h"

#include <ctype.h>
#include <stdlib.h>
#include <sys/stat.h>
#if !TS_HOST_IS_WINDOWS
#include <fcntl.h>
#include <unistd.h>
#endif

uint64_t ts_rng_next(uint64_t *state)
{
    /* splitmix64: fast, good quality, state kept by the caller (no globals,
     * so every thread can own its generator without synchronization). */
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

uint64_t ts_rng_range(uint64_t *state, uint64_t bound)
{
    return bound == 0 ? 0 : ts_rng_next(state) % bound;
}

void ts_fill_array_u32(uint32_t *array, size_t count, uint64_t seed)
{
    uint64_t state = seed;
    for (size_t i = 0; i < count; i++)
        array[i] = (uint32_t)(ts_rng_next(&state) % 1000U);
}

uint64_t ts_sum_u32(const uint32_t *array, size_t begin, size_t end)
{
    uint64_t sum = 0;
    for (size_t i = begin; i < end; i++)
        sum += array[i];
    return sum;
}

uint64_t ts_generated_sum(uint64_t count, uint64_t seed)
{
    uint64_t state = seed;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < count; i++)
        sum += ts_rng_next(&state) % 1000U;
    return sum;
}

bool ts_is_prime(uint64_t n)
{
    if (n < 2)
        return false;
    if (n < 4)
        return true;
    if (n % 2 == 0 || n % 3 == 0)
        return false;
    for (uint64_t i = 5; i <= n / i; i += 6) {
        if (n % i == 0 || n % (i + 2) == 0)
            return false;
    }
    return true;
}

uint64_t ts_count_primes(uint64_t lo, uint64_t hi)
{
    uint64_t count = 0;
    if (lo > hi)
        return 0;
    for (uint64_t n = lo;; n++) {
        if (ts_is_prime(n))
            count++;
        if (n == hi)
            break;
    }
    return count;
}

/* ---- CRC-32: the lookup table is initialised exactly once, even if many
 * threads call ts_crc32() at the same moment, thanks to pthread_once(). ---- */
static uint32_t       g_crc_table[256];
static pthread_once_t g_crc_once = PTHREAD_ONCE_INIT;

static void crc_table_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1U) ? 0xEDB88320U ^ (c >> 1) : c >> 1;
        g_crc_table[i] = c;
    }
}

uint32_t ts_crc32_update(uint32_t crc, const void *data, size_t len)
{
    TS_PT_CHECK(pthread_once(&g_crc_once, crc_table_init));
    const unsigned char *p = data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++)
        crc = g_crc_table[(crc ^ p[i]) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

uint32_t ts_crc32(const void *data, size_t len) { return ts_crc32_update(0, data, len); }

uint64_t ts_fnv1a64(const void *data, size_t len, uint64_t hash)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < len; i++) {
        hash ^= p[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

void ts_block_generate(uint8_t *buf, size_t len, uint64_t seed)
{
    uint64_t state = seed;
    size_t i = 0;
    while (i < len) {
        uint64_t r = ts_rng_next(&state);
        for (int k = 0; k < 8 && i < len; k++, i++) {
            buf[i] = (uint8_t)(r & 0xFFU);
            r >>= 8;
        }
    }
}

/* ---------------- text statistics ---------------- */

void ts_text_stats_init(ts_text_stats_t *st) { memset(st, 0, sizeof *st); }

void ts_text_stats_feed(ts_text_stats_t *st, const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        st->bytes++;
        if (c == '\n')
            st->lines++;
        if (isspace(c)) {
            if (st->in_word) {
                st->words++;
                if (st->current_word > st->longest_word)
                    st->longest_word = st->current_word;
                st->in_word = false;
                st->current_word = 0;
            }
        } else {
            st->in_word = true;
            st->current_word++;
            if (c < 128 && isalpha(c)) {
                st->letters++;
                st->letter_freq[tolower(c) - 'a']++;
            } else if (c < 128 && isdigit(c)) {
                st->digits++;
            }
        }
    }
}

void ts_text_stats_finish(ts_text_stats_t *st)
{
    if (st->in_word) {
        st->words++;
        if (st->current_word > st->longest_word)
            st->longest_word = st->current_word;
        st->in_word = false;
        st->current_word = 0;
    }
}

void ts_text_top_letters(const ts_text_stats_t *st, char *out, size_t len)
{
    bool used[26] = { false };
    char tmp[64] = "";
    size_t pos = 0;
    for (int rank = 0; rank < 3; rank++) {
        int best = -1;
        for (int i = 0; i < 26; i++) {
            if (!used[i] && st->letter_freq[i] > 0 &&
                (best < 0 || st->letter_freq[i] > st->letter_freq[best]))
                best = i;
        }
        if (best < 0)
            break;
        used[best] = true;
        int n = snprintf(tmp + pos, sizeof tmp - pos, "%s%c:%u", rank ? " " : "", 'a' + best,
                         (unsigned)st->letter_freq[best]);
        if (n < 0 || (size_t)n >= sizeof tmp - pos)
            break;
        pos += (size_t)n;
    }
    ts_strlcpy(out, pos ? tmp : "-", len);
}

int ts_file_analyze(const char *path, ts_text_stats_t *stats, uint32_t *crc_out, char *err,
                    size_t errlen)
{
    char ebuf[96];
    struct stat st;
#if TS_HOST_IS_WINDOWS
    if (stat(path, &st) != 0) {
        int e = errno;
        snprintf(err, errlen, "Không mở được '%s': %s", path, ts_strerror(e, ebuf, sizeof ebuf));
        return e;
    }
    if (S_ISDIR(st.st_mode)) {
        snprintf(err, errlen, "'%s' là thư mục", path);
        return EISDIR;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        int e = errno;
        snprintf(err, errlen, "Không mở được '%s': %s", path, ts_strerror(e, ebuf, sizeof ebuf));
        return e;
    }
#else
    /* Opening a FIFO without a writer must never block pool shutdown. */
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    int error = 0;
    FILE *f = NULL;
    if (fd < 0 || fstat(fd, &st) != 0)
        error = errno;
    else if (!S_ISREG(st.st_mode))
        error = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
    else if ((f = fdopen(fd, "rb")) == NULL)
        error = errno;
    if (error != 0) {
        if (fd >= 0)
            close(fd);
        snprintf(err, errlen, "Không thể đọc '%s' như tệp thông thường: %s", path,
                 ts_strerror(error, ebuf, sizeof ebuf));
        return error;
    }
#endif
    char *buf = malloc(64 * 1024);
    if (buf == NULL) {
        fclose(f);
        snprintf(err, errlen, "Không đủ bộ nhớ");
        return ENOMEM;
    }
    ts_text_stats_init(stats);
    uint32_t crc = 0;
    size_t n;
    do {
        n = fread(buf, 1, 64 * 1024, f);
        ts_text_stats_feed(stats, buf, n);
        crc = ts_crc32_update(crc, buf, n);
    } while (n == 64 * 1024);
    int rc = 0;
    if (ferror(f)) {
        rc = EIO;
        snprintf(err, errlen, "Lỗi đọc '%s'", path);
    }
    free(buf);
    fclose(f);
    ts_text_stats_finish(stats);
    if (crc_out != NULL)
        *crc_out = crc;
    return rc;
}
