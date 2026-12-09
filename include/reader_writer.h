/*
 * reader_writer.h - Module 8: Reader-Writer problem with pthread_rwlock_t.
 *
 * Readers take the lock in shared mode (many at once), writers in exclusive
 * mode. The shared "database" keeps an invariant (all records equal the
 * version number) so that any exclusion violation is detected by readers.
 * The same workload can be run with a plain mutex for comparison.
 *
 * Fairness: POSIX does not define whether pthread_rwlock prefers readers or
 * writers. Writer starvation is therefore possible on some implementations;
 * the module measures the maximum writer wait instead of assuming fairness.
 */
#ifndef TS_READER_WRITER_H
#define TS_READER_WRITER_H

#include "common.h"
#include "report.h"

typedef enum {
    RW_LOCK_COMPARE = 0,
    RW_LOCK_RWLOCK,
    RW_LOCK_MUTEX
} rw_lock_kind_t;

typedef struct {
    int            readers;
    int            writers;
    int            ops;         /* operations per thread */
    int            read_us;
    int            write_us;
    int            think_us;
    rw_lock_kind_t lock;
} rw_config_t;

typedef struct {
    rw_lock_kind_t lock;
    long     reads;
    long     writes;
    uint64_t read_wait_total_ns, read_wait_max_ns;
    uint64_t write_wait_total_ns, write_wait_max_ns;
    long     read_contention;      /* tryrdlock / trylock returned EBUSY */
    long     write_contention;     /* trywrlock / trylock returned EBUSY */
    int      max_concurrent_readers;
    long     violations;           /* exclusion rules broken: must be 0  */
    long     inconsistent_reads;   /* invariant broken: must be 0        */
    uint64_t final_version;
    uint64_t elapsed_ns;
    double   throughput;
} rw_run_t;

typedef struct {
    int      count;
    rw_run_t runs[2];
    bool     cancelled;
} rw_result_t;

void rw_default_config(rw_config_t *cfg);
int  rw_validate(const rw_config_t *cfg, char *err, size_t errlen);
int  rw_run(const rw_config_t *cfg, rw_result_t *res);
void rw_report(const rw_config_t *cfg, const rw_result_t *res, ts_report_t *rep);
const char *rw_lock_name(rw_lock_kind_t kind);

#endif /* TS_READER_WRITER_H */
