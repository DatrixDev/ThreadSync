/*
 * lock_order.h - Runtime checker for the lock hierarchy (Resource Ordering).
 *
 * Deadlock prevention by resource ordering: every lock of the Concurrent
 * Task Processing System has a rank, and a thread may only acquire a lock
 * whose rank is strictly greater than the rank of every lock it already
 * holds. A circular wait is then impossible.
 *
 * Each thread keeps a small thread-local stack of held ranks. A violation is
 * logged as an ERROR and counted (the automated tests assert zero).
 *
 * Global hierarchy (outermost first):
 *   10 TASK_REGISTRY (pthread_rwlock)  -> 20 TASK_STATS (mutex)
 *   30 TASK_INTAKE   (mutex, never nested with the others)
 *   (logger and monitor mutexes are leaf locks and are not tracked here)
 */
#ifndef TS_LOCK_ORDER_H
#define TS_LOCK_ORDER_H

#include <stdbool.h>

enum {
    TS_RANK_TASK_REGISTRY = 10,
    TS_RANK_TASK_STATS    = 20,
    TS_RANK_TASK_INTAKE   = 30
};

void lock_order_acquire(int rank, const char *name);
void lock_order_release(int rank);
long lock_order_violations(void);
void lock_order_reset_violations(void);
int  lock_order_depth(void);

#endif /* TS_LOCK_ORDER_H */
