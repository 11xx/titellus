#ifndef TIT_POOL_H
#define TIT_POOL_H

#include <stdbool.h>
#include <stdint.h>

#include "memory.h"

enum {
    TIT_MAX_THREADS = 64,
};

/* Threads that share out numbered pieces of work. The thread that opens a pool is one of its workers. */
typedef struct tit_pool tit_pool;

/* One piece of work. worker is below the number of threads and belongs to one thread. */
typedef void (*tit_task)(void *context, uint32_t worker, uint32_t index);

/*
 * Starts one helper at once, which starts others while the caller goes on: up to at_first threads with the calling one,
 * which is two or more, or up to threads when that is fewer. Null when memory runs out; a thread that does not start is
 * done without. The helpers take the memory of memory.h from the heap, which has as many workers and outlives the pool;
 * the calling thread has entered it as worker 0. Without one the pool has its own, for the calling thread too, and what
 * was taken from it goes with the pool.
 */
tit_pool *tit_pool_open(uint32_t threads, uint32_t at_first, tit_heap *heap);

/*
 * Asks this function, or none when it is null, before each piece of work whether to stop. Once it has said so, there is
 * no more memory, and whatever needs some fails; pieces that need none still run. The function may use this library.
 */
void tit_pool_watch(tit_pool *pool, bool (*cancelled)(void *context), void *context);
bool tit_pool_is_stopped(const tit_pool *pool);

/* Lets so many threads take part, or all of them. Those that run already stay. */
void tit_pool_want(tit_pool *pool, uint32_t threads);
void tit_pool_widen(tit_pool *pool);
void tit_pool_close(tit_pool *pool);

/* Takes back all memory that was taken from the pool's heap, to give it out anew. No work may be going on. */
void tit_pool_reset(tit_pool *pool);

uint32_t tit_pool_threads(const tit_pool *pool);

/*
 * How many sums tasks need that each add to one of them: as many as threads, or as tasks if there are fewer. The other
 * function says which one is for a task.
 */
static inline uint32_t tit_pool_sums(const tit_pool *pool, uint32_t tasks) {
    const uint32_t threads = tit_pool_threads(pool);
    return (tasks < threads) ? tasks : threads;
}

static inline uint32_t tit_pool_sum_of(uint32_t sums, uint32_t tasks, uint32_t worker, uint32_t index) {
    return (sums < tasks) ? worker : index;
}

/*
 * Returns when task has been called once for each index below count, which is at most 1 << 31, in no fixed order. A
 * task can call it too: threads without work help wherever pieces are left, and those that wait for the end of a run
 * with what its pieces have begun.
 */
void tit_pool_run(tit_pool *pool, uint32_t count, tit_task task, void *context);

/*
 * The same for the last run of a pool: helpers that find nothing left to do end while the others go on, so that closing
 * the pool need not wait for them. Whatever is run afterwards may find no helper left. The other function tells that
 * this has been called, and is false for a pool without helpers.
 */
bool tit_pool_is_over(const tit_pool *pool);
void tit_pool_run_last(tit_pool *pool, uint32_t count, tit_task task, void *context);

/* Pieces that helpers do while the caller goes on. It stays where it is until it has ended; the pool fills it in. */
typedef struct tit_run {
    struct tit_run *next_run;
    const struct tit_run *outer; /* one of whose pieces has begun this run, or null */
    tit_task task;
    void *context;
    uint32_t count;
    uint32_t helpers; /* that are inside; guarded by the lock of the pool */
    _Atomic uint32_t next;
} tit_run;

/* Helpers prefer what was begun or run later. */
void tit_pool_begin(tit_pool *pool, tit_run *run, uint32_t count, tit_task task, void *context);

/* Returns when all pieces are done, and helps with those that are left. */
void tit_pool_end(tit_pool *pool, tit_run *run);

#endif
