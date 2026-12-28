#ifndef TIT_POOL_H
#define TIT_POOL_H

#include <stdbool.h>
#include <stdint.h>

enum {
    TIT_MAX_THREADS = 64,
};

/* Threads that share out numbered pieces of work. The thread that opens a pool is one of its workers. */
typedef struct tit_pool tit_pool;

/* One piece of work. worker is below the number of threads and belongs to one thread at a time. */
typedef void (*tit_task)(void *context, uint32_t worker, uint32_t index);

/* Null when memory runs out. A thread that cannot be started is done without. */
tit_pool *tit_pool_open(uint32_t threads);
void tit_pool_close(tit_pool *pool);

uint32_t tit_pool_threads(const tit_pool *pool);

/* Returns when task has been called once for each index below count, in no fixed order. */
void tit_pool_run(tit_pool *pool, uint32_t count, tit_task task, void *context);

#endif
