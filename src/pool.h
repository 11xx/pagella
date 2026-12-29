#ifndef PT_POOL_H
#define PT_POOL_H

#include <stdint.h>

enum {
    PT_MOST_THREADS = 64,
};

/* Threads that share out numbered pieces of work. The one that opens a pool is one of them. */
typedef struct pt_pool pt_pool;

/* One piece of work. worker is below the number of threads and belongs to one thread. */
typedef void (*pt_task)(void *context, uint32_t worker, uint32_t index);

/* Null without memory. Threads that do not start are done without. */
pt_pool *pt_pool_open(uint32_t threads);
void pt_pool_close(pt_pool *pool);
uint32_t pt_pool_threads(const pt_pool *pool);

/* Returns when task has been called once for each index below count. Each thread gets its indices in rising order. */
void pt_pool_run(pt_pool *pool, uint32_t count, pt_task task, void *context);

#endif
