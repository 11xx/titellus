#include "pool.h"

#include <stdatomic.h>
#include <stdlib.h>

#include <pthread.h>

typedef struct helper {
    tit_pool *pool;
    uint32_t worker;
    pthread_t thread;
    bool runs;
} helper;

/* A call of tit_pool_run. It lies in its caller's stack frame, and in the pool's list as long as pieces are left. */
typedef struct run {
    struct run *next_run;
    tit_task task;
    void *context;
    uint32_t count;
    uint32_t helpers; /* that are inside; guarded by the lock */
    _Atomic uint32_t next;
} run;

struct tit_pool {
    uint32_t threads; /* as many as were asked for, or 1 when no helper could be started */
    pthread_mutex_t lock; /* guards what follows */
    pthread_cond_t wake;
    pthread_cond_t done;
    run *runs; /* the latest first */
    uint32_t idle; /* helpers that wait */
    uint32_t wanted; /* threads, the caller's among them */
    uint32_t begun; /* threads that run or are about to */
    bool closing;
    tit_heap *heap;
    tit_heap_worker *former; /* where the owner took its memory from before */
    bool owns_heap;
    bool (*cancelled)(void *context); /* or null */
    void *cancel_context;
    helper helpers[TIT_MAX_THREADS];
};

/* What this thread is in the pool that started it, if one has. */
static _Thread_local const helper *own_helper;

/* Any other pool, such as one that a function of the caller opens on a helper, takes the thread for its first one. */
static uint32_t worker_in(const tit_pool *pool) {
    return (own_helper != NULL && own_helper->pool == pool) ? own_helper->worker : 0U;
}

static void look_for_cancel(tit_pool *pool) {
    if (pool->cancelled != NULL && !tit_heap_is_stopped(pool->heap) &&
        tit_ask_caller(pool->cancelled, pool->cancel_context)) {
        tit_heap_stop(pool->heap);
    }
}

static void work(tit_pool *pool, run *r) {
    const uint32_t worker = worker_in(pool);
    for (;;) {
        const uint32_t index = atomic_fetch_add_explicit(&r->next, 1U, memory_order_relaxed);
        if (index >= r->count) {
            return;
        }
        look_for_cancel(pool);
        r->task(r->context, worker, index);
    }
}

static run *find_run(tit_pool *pool) {
    for (run *r = pool->runs; r != NULL; r = r->next_run) {
        if (atomic_load_explicit(&r->next, memory_order_relaxed) < r->count) {
            return r;
        }
    }
    return NULL;
}

static void *help(void *arg);

static bool start_helper(tit_pool *pool, uint32_t worker) {
    helper *h = &pool->helpers[worker];
    h->pool = pool;
    h->worker = worker;
    h->runs = pthread_create(&h->thread, NULL, help, h) == 0;
    return h->runs;
}

static void *help(void *arg) {
    const helper *self = arg;
    tit_pool *pool = self->pool;
    own_helper = self;
    (void)tit_heap_enter(pool->heap, self->worker);
    if (self->worker == 2U || pool->threads == 2U) { /* the first one starts others meanwhile */
        tit_heap_prepare(pool->heap);
    }
    pthread_mutex_lock(&pool->lock);
    while (!pool->closing) {
        if (pool->begun < pool->wanted) { /* starting threads takes a while, and the owner has better things to do */
            const uint32_t worker = pool->begun++;
            pthread_mutex_unlock(&pool->lock);
            (void)start_helper(pool, worker);
            pthread_mutex_lock(&pool->lock);
            continue;
        }
        run *r = find_run(pool);
        if (r == NULL) {
            pool->idle += 1U;
            pthread_cond_wait(&pool->wake, &pool->lock);
            pool->idle -= 1U;
            continue;
        }
        r->helpers += 1U;
        pthread_mutex_unlock(&pool->lock);
        work(pool, r);
        pthread_mutex_lock(&pool->lock);
        r->helpers -= 1U;
        if (r->helpers == 0U) {
            pthread_cond_broadcast(&pool->done);
        }
    }
    pthread_mutex_unlock(&pool->lock);
    return NULL;
}

tit_pool *tit_pool_open(uint32_t threads, uint32_t at_first, tit_heap *heap) {
    tit_pool *pool = calloc(1, sizeof *pool);
    if (pool == NULL) {
        return NULL;
    }
    threads = (threads > TIT_MAX_THREADS) ? TIT_MAX_THREADS : threads;
    pool->threads = (threads == 0U) ? 1U : threads;
    pool->wanted = (pool->threads < at_first) ? pool->threads : at_first;
    pool->begun = 2U;
    pool->owns_heap = heap == NULL;
    pool->heap = pool->owns_heap ? tit_heap_open(pool->threads, TIT_HEAP_UNLIMITED) : heap;
    if (pool->heap == NULL) {
        free(pool);
        return NULL;
    }
    if (pool->owns_heap) {
        pool->former = tit_heap_enter(pool->heap, 0U);
    }
    pthread_mutex_init(&pool->lock, NULL);
    pthread_cond_init(&pool->wake, NULL);
    pthread_cond_init(&pool->done, NULL);
    if (threads > 1U && !start_helper(pool, 1U)) {
        pool->threads = 1U;
    }
    return pool;
}

void tit_pool_widen(tit_pool *pool) {
    if (pool->threads > 1U) {
        pthread_mutex_lock(&pool->lock);
        pool->wanted = pool->threads;
        pthread_cond_signal(&pool->wake);
        pthread_mutex_unlock(&pool->lock);
    }
}

void tit_pool_close(tit_pool *pool) {
    if (pool == NULL) {
        return;
    }
    pthread_mutex_lock(&pool->lock);
    pool->closing = true;
    pthread_cond_broadcast(&pool->wake);
    pthread_mutex_unlock(&pool->lock);
    /* A helper is joined before those that it may have started later, so all of these are known by then. */
    for (uint32_t joined = 1; joined < pool->threads; ++joined) {
        if (pool->helpers[joined].runs) {
            pthread_join(pool->helpers[joined].thread, NULL);
        }
    }
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->wake);
    pthread_mutex_destroy(&pool->lock);
    if (pool->owns_heap) {
        tit_heap_leave(pool->former);
        tit_heap_close(pool->heap);
    }
    free(pool);
}

void tit_pool_watch(tit_pool *pool, bool (*cancelled)(void *context), void *context) {
    pool->cancelled = cancelled;
    pool->cancel_context = context;
}

bool tit_pool_is_stopped(const tit_pool *pool) {
    return tit_heap_is_stopped(pool->heap);
}

uint32_t tit_pool_threads(const tit_pool *pool) {
    return pool->threads;
}

void tit_pool_run(tit_pool *pool, uint32_t count, tit_task task, void *context) {
    if (count <= 1U || pool->threads == 1U) {
        for (uint32_t i = 0; i < count; ++i) {
            look_for_cancel(pool);
            task(context, worker_in(pool), i);
        }
        return;
    }
    run r = {.task = task, .context = context, .count = count};
    pthread_mutex_lock(&pool->lock);
    r.next_run = pool->runs;
    pool->runs = &r;
    for (uint32_t i = 0; i < pool->idle && i + 1U < count; ++i) {
        pthread_cond_signal(&pool->wake);
    }
    pthread_mutex_unlock(&pool->lock);
    work(pool, &r);
    /* Helping another run while waiting would let two pieces of that run have the same worker. */
    pthread_mutex_lock(&pool->lock);
    run **link = &pool->runs;
    while (*link != &r) {
        link = &(*link)->next_run;
    }
    *link = r.next_run;
    while (r.helpers > 0U) {
        pthread_cond_wait(&pool->done, &pool->lock);
    }
    pthread_mutex_unlock(&pool->lock);
}
