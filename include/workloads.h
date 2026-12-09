/*
 * workloads.h - Real computational kernels shared by the modules.
 *
 * These functions perform genuine work (prime testing, summation, CRC-32,
 * FNV-1a hashing, text analysis, file reading). They are pure or reentrant,
 * so they can be called concurrently from any number of threads.
 */
#ifndef TS_WORKLOADS_H
#define TS_WORKLOADS_H

#include "common.h"

/* Deterministic pseudo random generator (splitmix64), one state per thread. */
uint64_t ts_rng_next(uint64_t *state);
uint64_t ts_rng_range(uint64_t *state, uint64_t bound);   /* [0, bound) */

void     ts_fill_array_u32(uint32_t *array, size_t count, uint64_t seed);
uint64_t ts_sum_u32(const uint32_t *array, size_t begin, size_t end);
uint64_t ts_generated_sum(uint64_t count, uint64_t seed); /* sum without storing */

bool     ts_is_prime(uint64_t n);
uint64_t ts_count_primes(uint64_t lo, uint64_t hi);       /* inclusive range */

/* CRC-32 (IEEE 802.3). The table is built once with pthread_once(). */
uint32_t ts_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t ts_crc32(const void *data, size_t len);
uint64_t ts_fnv1a64(const void *data, size_t len, uint64_t hash);
#define TS_FNV1A64_INIT 0xcbf29ce484222325ULL

void ts_block_generate(uint8_t *buf, size_t len, uint64_t seed);

/* Streaming text statistics (wc-like). */
typedef struct {
    uint64_t lines;
    uint64_t words;
    uint64_t bytes;
    uint64_t letters;
    uint64_t digits;
    uint64_t longest_word;
    uint32_t letter_freq[26];
    /* scanner state kept between chunks */
    bool     in_word;
    uint64_t current_word;
} ts_text_stats_t;

void ts_text_stats_init(ts_text_stats_t *st);
void ts_text_stats_feed(ts_text_stats_t *st, const char *buf, size_t len);
void ts_text_stats_finish(ts_text_stats_t *st);
void ts_text_top_letters(const ts_text_stats_t *st, char *out, size_t len);

/*
 * Reads a file in chunks, computing text statistics and CRC-32 at the same
 * time. Returns 0 or an errno value (ENOENT, EACCES, ...) and fills err.
 */
int ts_file_analyze(const char *path, ts_text_stats_t *stats, uint32_t *crc_out,
                    char *err, size_t errlen);

#endif /* TS_WORKLOADS_H */
