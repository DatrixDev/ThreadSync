/*
 * lock_order.c - Thread-local lock rank stack (Resource Ordering checker).
 *
 * Each thread records the ranks of the tracked locks it currently holds.
 * Acquiring a lock whose rank is not strictly greater than the top of the
 * stack would allow a circular wait, so it is reported as a violation.
 * Thread-local storage means no synchronization is needed for the stack;
 * only the global violation counter is an atomic.
 */
#include "lock_order.h"

#include "logger.h"

#include <stdatomic.h>

#define LOCK_ORDER_MAX_DEPTH 8

static _Thread_local int t_ranks[LOCK_ORDER_MAX_DEPTH];
static _Thread_local int t_depth;
static atomic_long       g_violations;

void lock_order_acquire(int rank, const char *name)
{
    if (t_depth > 0 && rank <= t_ranks[t_depth - 1]) {
        atomic_fetch_add(&g_violations, 1);
        LOG_ERROR("LockOrder", "violation: acquiring %s (rank %d) while holding rank %d",
                  name != NULL ? name : "?", rank, t_ranks[t_depth - 1]);
    }
    if (t_depth < LOCK_ORDER_MAX_DEPTH) {
        t_ranks[t_depth++] = rank;
    } else {
        atomic_fetch_add(&g_violations, 1);
        LOG_ERROR("LockOrder", "lock nesting deeper than %d", LOCK_ORDER_MAX_DEPTH);
    }
}

void lock_order_release(int rank)
{
    /* Normally the released lock is on top; search downwards to be robust. */
    for (int i = t_depth - 1; i >= 0; i--) {
        if (t_ranks[i] == rank) {
            for (int k = i; k < t_depth - 1; k++)
                t_ranks[k] = t_ranks[k + 1];
            t_depth--;
            return;
        }
    }
    atomic_fetch_add(&g_violations, 1);
    LOG_ERROR("LockOrder", "releasing rank %d that is not held", rank);
}

long lock_order_violations(void) { return atomic_load(&g_violations); }
void lock_order_reset_violations(void) { atomic_store(&g_violations, 0); }
int  lock_order_depth(void) { return t_depth; }
