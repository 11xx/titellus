#include "pool.h"

#include <sched.h>
#include <stdatomic.h>

#include "check.h"
#include "memory.h"

enum {
    PIECES = 1000,
    ROUNDS = 200,
    BLOCKS = 24, /* with more memory than is readied at once */
    LARGE = 5 << 20,
};

typedef struct tally {
    _Atomic uint32_t seen[PIECES];
    uint32_t threads;
} tally;

static void count_piece(void *context, uint32_t worker, uint32_t index) {
    tally *t = context;
    CHECK(worker < t->threads);
    atomic_fetch_add(&t->seen[index], 1U);
}

static void clear(tally *t) {
    for (uint32_t i = 0; i < PIECES; ++i) {
        atomic_store(&t->seen[i], 0U);
    }
}

static void check_seen(tally *t, uint32_t count) {
    for (uint32_t i = 0; i < PIECES; ++i) {
        CHECK(atomic_load(&t->seen[i]) == ((i < count) ? 1U : 0U));
    }
}

/* A run that goes on behind others, and a last one that helpers leave by themselves. */
static void check_runs_behind(uint32_t threads, uint32_t at_first) {
    static tally behind;
    static tally before;
    tit_pool *pool = tit_pool_open(threads, at_first, NULL);
    CHECK(pool != NULL);
    behind.threads = tit_pool_threads(pool);
    before.threads = behind.threads;
    clear(&behind);
    tit_run run;
    tit_pool_begin(pool, &run, PIECES, count_piece, &behind);
    for (uint32_t round = 0; round < 3U; ++round) {
        clear(&before);
        tit_pool_run(pool, PIECES / 2U, count_piece, &before);
        check_seen(&before, PIECES / 2U);
        tit_pool_want(pool, round + 3U);
    }
    CHECK(!tit_pool_is_over(pool));
    clear(&before);
    tit_pool_run_last(pool, PIECES, count_piece, &before);
    check_seen(&before, PIECES);
    CHECK(tit_pool_is_over(pool) == (behind.threads > 1U));
    tit_pool_end(pool, &run);
    check_seen(&behind, PIECES);
    clear(&before);
    tit_pool_run(pool, PIECES, count_piece, &before); /* which the caller does alone, if it has to */
    check_seen(&before, PIECES);
    tit_pool_close(pool);
}

/* Pieces that wait for each other, and what they begin. */
typedef struct meeting {
    tit_pool *pool;
    _Atomic uint32_t outer;
    _Atomic uint32_t inner;
} meeting;

static void wait_for_both(_Atomic uint32_t *here) {
    atomic_fetch_add(here, 1U);
    while (atomic_load(here) < 2U) {
        (void)sched_yield();
    }
}

static void meet(void *context, uint32_t worker, uint32_t index) {
    meeting *m = context;
    (void)worker;
    (void)index;
    wait_for_both(&m->inner);
}

static void begin_meeting(void *context, uint32_t worker, uint32_t index) {
    meeting *m = context;
    (void)worker;
    wait_for_both(&m->outer);
    if (index == 0U) {
        tit_pool_run(m->pool, 2U, meet, m);
    }
}

/* With two threads, the inner pieces only meet when the thread that waits for the end of the outer run helps. */
static void check_help_within(void) {
    tit_pool *pool = tit_pool_open(2U, 2U, NULL);
    CHECK(pool != NULL);
    for (uint32_t round = 0; tit_pool_threads(pool) == 2U && round < ROUNDS; ++round) {
        meeting m = {.pool = pool};
        tit_pool_run(pool, 2U, begin_meeting, &m);
        CHECK(atomic_load(&m.inner) == 2U);
    }
    tit_pool_close(pool);
}

enum {
    OUTER = 6,
    MIDDLE = 7,
    INNER = 5,
};

/* Runs within runs, where nobody may do two pieces of one run at a time. */
typedef struct nested {
    tit_pool *pool;
    uint32_t depth;
    _Atomic bool is_busy[TIT_MAX_THREADS];
    _Atomic uint32_t done;
} nested;

static void do_nested(void *context, uint32_t worker, uint32_t index) {
    static const uint32_t counts[] = {OUTER, MIDDLE, INNER};
    nested *n = context;
    CHECK(!atomic_exchange(&n->is_busy[worker], true));
    if (n->depth + 1U < sizeof counts / sizeof *counts) {
        nested within = {.pool = n->pool, .depth = n->depth + 1U};
        tit_pool_run(n->pool, counts[within.depth] - index % 3U, do_nested, &within);
        CHECK(atomic_load(&within.done) == counts[within.depth] - index % 3U);
    }
    atomic_fetch_add(&n->done, 1U);
    atomic_store(&n->is_busy[worker], false);
}

static void check_nested(uint32_t threads) {
    tit_pool *pool = tit_pool_open(threads, threads, NULL);
    CHECK(pool != NULL);
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        nested n = {.pool = pool};
        tit_pool_run(pool, OUTER, do_nested, &n);
        CHECK(atomic_load(&n.done) == OUTER);
    }
    tit_pool_close(pool);
}

/* Takes a block of zeros and marks it, while other threads take theirs and ready memory for later. */
static void take_block(void *context, uint32_t worker, uint32_t index) {
    uint8_t **blocks = context;
    (void)worker;
    const size_t size = (index % 3U == 0U) ? LARGE : (size_t)LARGE / 7U * (index % 3U);
    uint8_t *block = tit_new_zeroed(size, 1U);
    CHECK(block != NULL);
    for (size_t at = 0; at < size; at += 512U) {
        CHECK(block[at] == 0U);
        block[at] = (uint8_t)(index + 1U);
    }
    blocks[index] = block;
}

/* Memory that is readied ahead of its use is that of nobody else, also where it has been used before. */
static void check_memory(uint32_t threads) {
    tit_pool *pool = tit_pool_open(threads, threads, NULL);
    CHECK(pool != NULL);
    for (uint32_t bits = 47U; bits < sizeof(size_t) * 8U; ++bits) { /* more than any machine has */
        CHECK(tit_new(((size_t)1 << bits) + 1U) == NULL);
        CHECK(tit_new_zeroed(((size_t)1 << (bits - 4U)) + 1U, 16U) == NULL);
    }
    for (uint32_t round = 0; round < 4U; ++round) {
        uint8_t *blocks[BLOCKS];
        tit_pool_run(pool, BLOCKS, take_block, blocks);
        for (uint32_t i = 0; i < BLOCKS; ++i) {
            const size_t size = (i % 3U == 0U) ? LARGE : (size_t)LARGE / 7U * (i % 3U);
            for (size_t at = 0; at < size; at += 512U) {
                CHECK(blocks[i][at] == i + 1U);
            }
        }
        if (round % 2U == 1U) {
            tit_pool_reset(pool);
        }
    }
    static tally t;
    t.threads = tit_pool_threads(pool);
    clear(&t);
    tit_pool_run_last(pool, 1U, count_piece, &t);
    check_seen(&t, 1U);
    CHECK(tit_pool_is_over(pool) == (t.threads > 1U));
    tit_pool_close(pool);
}

int main(int argc, char **argv) {
    const uint32_t step = step_of(argc, argv);
    for (uint32_t threads = 1; threads <= 8U; threads += step) {
        check_memory(threads);
        check_nested(threads);
    }
    check_help_within();
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        check_runs_behind(1U + round % 8U, 2U + round % 3U);
    }
    for (uint32_t threads = 1; threads <= 8U; threads += step) {
        tit_pool *pool = tit_pool_open(threads, 2U, NULL);
        CHECK(pool != NULL);
        static tally t;
        t.threads = tit_pool_threads(pool);
        for (uint32_t round = 1; round <= ROUNDS; ++round) {
            const uint32_t count = round * 5U;
            for (uint32_t i = 0; i < PIECES; ++i) {
                atomic_store(&t.seen[i], 0U);
            }
            tit_pool_run(pool, count, count_piece, &t);
            for (uint32_t i = 0; i < PIECES; ++i) {
                CHECK(atomic_load(&t.seen[i]) == ((i < count) ? 1U : 0U));
            }
        }
        tit_pool_close(pool);
    }
    return 0;
}
