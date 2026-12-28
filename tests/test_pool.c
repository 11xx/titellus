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

int main(void) {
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
