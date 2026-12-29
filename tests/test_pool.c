#include "pool.h"

#include <stdatomic.h>

#include "check.h"

enum {
    PIECES = 1000,
    ROUNDS = 200,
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

int main(void) {
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        check_runs_behind(1U + round % 8U, 2U + round % 3U);
    }
    for (uint32_t threads = 1; threads <= 8U; ++threads) {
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
