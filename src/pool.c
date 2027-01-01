#include "pool.h"

#include <stdatomic.h>
#include <stdlib.h>

#include <pthread.h>

enum {
    PREPARER = 3, /* the worker that readies memory */
};

typedef struct helper {
    tit_pool *pool;
    uint32_t worker;
    pthread_t thread;
    bool runs;
} helper;

struct tit_pool {
    uint32_t threads; /* as many as were asked for, or 1 when no helper could be started */
    pthread_mutex_t lock; /* guards what follows */
    pthread_cond_t wake;
    pthread_cond_t done;
    tit_run *runs; /* those with pieces left and some without, the latest first */
    uint32_t idle; /* helpers that wait */
    uint32_t waiting; /* threads that wait for the end of a run */
    uint32_t wanted; /* threads, the caller's among them */
    uint32_t begun; /* threads that run or are about to */
    _Atomic bool is_last; /* no other run follows those that are there; written under the lock */
    tit_heap *heap;
    tit_heap_worker *former; /* where the owner took its memory from before */
    bool owns_heap;
    bool (*cancelled)(void *context); /* or null */
    void *cancel_context;
    helper helpers[TIT_MAX_THREADS];
};

/* What this thread is in the pool that started it, if one has. */
static _Thread_local const helper *own_helper;

/* The run that this thread is doing a piece of, if any, and its pool. */
typedef struct place {
    const tit_pool *pool;
    const tit_run *run;
} place;

static _Thread_local place own_place;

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

static void work(tit_pool *pool, tit_run *r) {
    const uint32_t worker = worker_in(pool);
    const place before = own_place;
    own_place = (place){.pool = pool, .run = r};
    for (;;) {
        const uint32_t index = atomic_fetch_add_explicit(&r->next, 1U, memory_order_relaxed);
        if (index >= r->count) {
            break;
        }
        look_for_cancel(pool);
        r->task(r->context, worker, index);
    }
    own_place = before;
}

static bool is_within(const tit_run *r, const tit_run *outer) {
    while (r != NULL && r != outer) {
        r = r->outer;
    }
    return r == outer;
}

/* The latest run with pieces left, of those that pieces of outer have begun where it is not null. */
static tit_run *find_run(tit_pool *pool, const tit_run *outer) {
    for (tit_run *r = pool->runs; r != NULL; r = r->next_run) {
        if (atomic_load_explicit(&r->next, memory_order_relaxed) < r->count && is_within(r, outer)) {
            return r;
        }
    }
    return NULL;
}

/* Does pieces of a listed run. The lock is held before and after. */
static void help_with(tit_pool *pool, tit_run *r) {
    r->helpers += 1U;
    pthread_mutex_unlock(&pool->lock);
    work(pool, r);
    pthread_mutex_lock(&pool->lock);
    r->helpers -= 1U;
    if (r->helpers == 0U) {
        pthread_cond_broadcast(&pool->done);
    }
}

static void *help(void *arg);

static bool start_helper(tit_pool *pool, uint32_t worker) {
    helper *h = &pool->helpers[worker];
    h->pool = pool;
    h->worker = worker;
    h->runs = pthread_create(&h->thread, NULL, help, h) == 0;
    return h->runs;
}

/* The helper that readies memory: one that the caller does not wait for, if there are so many. */
static bool prepares_memory(const helper *h) {
    const uint32_t last = h->pool->threads - 1U;
    return h->worker == ((last < PREPARER) ? last : PREPARER);
}

static void *help(void *arg) {
    const helper *self = arg;
    tit_pool *pool = self->pool;
    own_helper = self;
    (void)tit_heap_enter(pool->heap, self->worker);
    bool has_started = false;
    bool has_prepared = !prepares_memory(self);
    bool is_ready = false; /* memory, as far as this thread can tell */
    pthread_mutex_lock(&pool->lock);
    for (;;) {
        tit_run *r = find_run(pool, NULL);
        if (r == NULL && pool->is_last) {
            break;
        }
        /* Starting a thread takes a while. Each helper starts one, and more only while there is nothing else to do. */
        if (pool->begun < pool->wanted && (r == NULL || !has_started)) {
            const uint32_t worker = pool->begun++;
            pthread_mutex_unlock(&pool->lock);
            has_started = start_helper(pool, worker);
            pthread_mutex_lock(&pool->lock);
            continue;
        }
        if (!has_prepared) {
            has_prepared = true;
            pthread_mutex_unlock(&pool->lock);
            (void)tit_heap_prepare(pool->heap);
            pthread_mutex_lock(&pool->lock);
            continue;
        }
        if (r == NULL && !is_ready) {
            pthread_mutex_unlock(&pool->lock);
            is_ready = !tit_heap_prepare(pool->heap);
            pthread_mutex_lock(&pool->lock);
            continue;
        }
        if (r == NULL) {
            pool->idle += 1U;
            pthread_cond_wait(&pool->wake, &pool->lock);
            pool->idle -= 1U;
            is_ready = false;
            continue;
        }
        help_with(pool, r);
        is_ready = false;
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

void tit_pool_want(tit_pool *pool, uint32_t threads) {
    threads = (threads > pool->threads) ? pool->threads : threads;
    if (threads > 1U) {
        pthread_mutex_lock(&pool->lock);
        pool->wanted = (threads > pool->wanted) ? threads : pool->wanted;
        if (pool->begun < pool->wanted) {
            pthread_cond_signal(&pool->wake);
        }
        pthread_mutex_unlock(&pool->lock);
    }
}

void tit_pool_widen(tit_pool *pool) {
    tit_pool_want(pool, pool->threads);
}

/* Lets helpers end that find nothing to do. */
static void dismiss(tit_pool *pool) {
    pthread_mutex_lock(&pool->lock);
    pool->is_last = true;
    pthread_cond_broadcast(&pool->wake);
    pthread_mutex_unlock(&pool->lock);
}

void tit_pool_close(tit_pool *pool) {
    if (pool == NULL) {
        return;
    }
    dismiss(pool);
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

void tit_pool_reset(tit_pool *pool) {
    tit_heap_reset(pool->heap);
}

void tit_pool_watch(tit_pool *pool, bool (*cancelled)(void *context), void *context) {
    pool->cancelled = cancelled;
    pool->cancel_context = context;
}

bool tit_pool_is_stopped(const tit_pool *pool) {
    return tit_heap_is_stopped(pool->heap);
}

bool tit_pool_is_over(const tit_pool *pool) {
    return pool->is_last;
}

uint32_t tit_pool_threads(const tit_pool *pool) {
    return pool->threads;
}

/* Lists a run and wakes so many helpers for it. When it is the last one, those that find nothing to do have to end. */
static void list_run(tit_pool *pool, tit_run *r, uint32_t helpers, bool is_last) {
    pthread_mutex_lock(&pool->lock);
    r->outer = (own_place.pool == pool) ? own_place.run : NULL;
    r->next_run = pool->runs;
    pool->runs = r;
    pool->is_last = pool->is_last || is_last;
    if (is_last) {
        pthread_cond_broadcast(&pool->wake);
    }
    for (uint32_t i = 0; !is_last && i < pool->idle && i < helpers; ++i) {
        pthread_cond_signal(&pool->wake);
    }
    if (pool->waiting > 0U && pool->idle < helpers && r->outer != NULL) {
        pthread_cond_broadcast(&pool->done);
    }
    pthread_mutex_unlock(&pool->lock);
}

void tit_pool_begin(tit_pool *pool, tit_run *run, uint32_t count, tit_task task, void *context) {
    *run = (tit_run){.task = task, .context = context, .count = count};
    list_run(pool, run, count, false);
}

void tit_pool_end(tit_pool *pool, tit_run *run) {
    work(pool, run);
    pthread_mutex_lock(&pool->lock);
    tit_run **link = &pool->runs;
    while (*link != run) {
        link = &(*link)->next_run;
    }
    *link = run->next_run;
    while (run->helpers > 0U) {
        /* This thread may be amid a piece of any other run, and two of one run must not have the same worker. */
        tit_run *inner = find_run(pool, run);
        if (inner != NULL) {
            help_with(pool, inner);
            continue;
        }
        pool->waiting += 1U;
        pthread_cond_wait(&pool->done, &pool->lock);
        pool->waiting -= 1U;
    }
    pthread_mutex_unlock(&pool->lock);
}

static void run_all(tit_pool *pool, uint32_t count, tit_task task, void *context, bool is_last) {
    if (count <= 1U || pool->threads == 1U) {
        if (is_last && pool->threads > 1U) {
            dismiss(pool);
        }
        for (uint32_t i = 0; i < count; ++i) {
            look_for_cancel(pool);
            task(context, worker_in(pool), i);
        }
        return;
    }
    tit_run run = {.task = task, .context = context, .count = count};
    list_run(pool, &run, count - 1U, is_last);
    tit_pool_end(pool, &run);
}

void tit_pool_run(tit_pool *pool, uint32_t count, tit_task task, void *context) {
    run_all(pool, count, task, context, false);
}

void tit_pool_run_last(tit_pool *pool, uint32_t count, tit_task task, void *context) {
    run_all(pool, count, task, context, true);
}
