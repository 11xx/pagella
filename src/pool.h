#ifndef PAG_POOL_H
#define PAG_POOL_H

#include <stddef.h>
#include <stdint.h>

enum {
    PAG_MOST_THREADS = 64,
};

/* Threads that share out numbered pieces of work. The one that opens a pool is one of them. */
typedef struct pag_pool pag_pool;

/* One piece of work. worker is below the number of threads and belongs to one thread. */
typedef void (*pag_task)(void *context, uint32_t worker, uint32_t index);

/* Null without memory. Threads that do not start are done without. */
pag_pool *pag_pool_open(uint32_t threads);
void pag_pool_close(pag_pool *pool);
uint32_t pag_pool_threads(const pag_pool *pool);

/* What a pool takes, without the stacks of its threads. */
size_t pag_pool_size(void);

/* Returns when task has been called once for each index below count. Each thread gets its indices in rising order. */
void pag_pool_run(pag_pool *pool, uint32_t count, pag_task task, void *context);

#endif
