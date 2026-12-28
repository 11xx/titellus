#include "pool.h"

#include <stdatomic.h>
#include <stdlib.h>

#include <pthread.h>

typedef struct helper {
    tit_pool *pool;
    uint32_t worker;
    pthread_t thread;
} helper;

struct tit_pool {
    uint32_t threads;
    pthread_mutex_t lock; /* guards what follows, except for the counter */
    pthread_cond_t wake;
    pthread_cond_t done;
    uint64_t round;
    uint32_t busy; /* helpers that have not finished this round */
    bool closing;
    tit_task task;
    void *context;
    uint32_t count;
    _Atomic uint32_t next;
    helper helpers[TIT_MAX_THREADS];
};

static void work(tit_pool *pool, uint32_t worker) {
    for (;;) {
        const uint32_t index = atomic_fetch_add_explicit(&pool->next, 1U, memory_order_relaxed);
        if (index >= pool->count) {
            return;
        }
        pool->task(pool->context, worker, index);
    }
}

static void *help(void *arg) {
    const helper *self = arg;
    tit_pool *pool = self->pool;
    uint64_t seen = 0;
    pthread_mutex_lock(&pool->lock);
    for (;;) {
        while (pool->round == seen && !pool->closing) {
            pthread_cond_wait(&pool->wake, &pool->lock);
        }
        if (pool->closing) {
            break;
        }
        seen = pool->round;
        pthread_mutex_unlock(&pool->lock);
        work(pool, self->worker);
        pthread_mutex_lock(&pool->lock);
        pool->busy -= 1U;
        if (pool->busy == 0U) {
            pthread_cond_signal(&pool->done);
        }
    }
    pthread_mutex_unlock(&pool->lock);
    return NULL;
}

tit_pool *tit_pool_open(uint32_t threads) {
    tit_pool *pool = calloc(1, sizeof *pool);
    if (pool == NULL) {
        return NULL;
    }
    pthread_mutex_init(&pool->lock, NULL);
    pthread_cond_init(&pool->wake, NULL);
    pthread_cond_init(&pool->done, NULL);
    threads = (threads > TIT_MAX_THREADS) ? TIT_MAX_THREADS : threads;
    pool->threads = 1U;
    while (pool->threads < threads) {
        helper *h = &pool->helpers[pool->threads];
        h->pool = pool;
        h->worker = pool->threads;
        if (pthread_create(&h->thread, NULL, help, h) != 0) {
            break;
        }
        pool->threads += 1U;
    }
    return pool;
}

void tit_pool_close(tit_pool *pool) {
    if (pool == NULL) {
        return;
    }
    pthread_mutex_lock(&pool->lock);
    pool->closing = true;
    pthread_cond_broadcast(&pool->wake);
    pthread_mutex_unlock(&pool->lock);
    for (uint32_t i = 1; i < pool->threads; ++i) {
        pthread_join(pool->helpers[i].thread, NULL);
    }
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->wake);
    pthread_mutex_destroy(&pool->lock);
    free(pool);
}

uint32_t tit_pool_threads(const tit_pool *pool) {
    return pool->threads;
}

void tit_pool_run(tit_pool *pool, uint32_t count, tit_task task, void *context) {
    if (count <= 1U || pool->threads == 1U) {
        for (uint32_t i = 0; i < count; ++i) {
            task(context, 0U, i);
        }
        return;
    }
    pthread_mutex_lock(&pool->lock);
    pool->task = task;
    pool->context = context;
    pool->count = count;
    atomic_store_explicit(&pool->next, 0U, memory_order_relaxed);
    pool->busy = pool->threads - 1U;
    pool->round += 1U;
    pthread_cond_broadcast(&pool->wake);
    pthread_mutex_unlock(&pool->lock);
    work(pool, 0U);
    pthread_mutex_lock(&pool->lock);
    while (pool->busy > 0U) {
        pthread_cond_wait(&pool->done, &pool->lock);
    }
    pthread_mutex_unlock(&pool->lock);
}
