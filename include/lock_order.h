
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

#endif 
