#include "relay.h"

#include <stdatomic.h>
#include <string.h>

#include "check.h"
#include "pool.h"

/* Threads hand pieces of all lengths on to each other. None may be lost, or be with two threads at a time. */
enum {
    PIECES = 23,
    LONGEST = 40,
    ROUNDS = 200,
};

typedef struct piece {
    uint32_t steps; /* still to do; without a lock, so that a tool for threads sees who shares it */
    uint32_t done;
} piece;

typedef struct job {
    tit_relay relay;
    piece pieces[PIECES];
    _Atomic bool gate; /* in front of the last step of each piece */
    uint32_t open_at; /* steps after which it opens */
    uint32_t fail_at;
    _Atomic uint32_t taken;
} job;

static void help(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    uint32_t taken[TIT_RELAY_PAIR];
    (void)worker;
    for (uint32_t count = tit_relay_take(&j->relay, index, taken, 0U); count > 0U;
         count = tit_relay_take(&j->relay, index, taken, count)) {
        const tit_relay_piece *pieces = j->relay.pieces;
        CHECK(count == 1U ||
              (taken[0] != taken[1] && pieces[taken[0]].kind != 0U && pieces[taken[0]].kind == pieces[taken[1]].kind));
        const uint32_t now = atomic_fetch_add(&j->taken, 1U) + 1U;
        if (now == j->open_at) {
            atomic_store(&j->gate, true);
            tit_relay_wake(&j->relay);
        }
        if (now == j->fail_at) {
            tit_relay_end(&j->relay);
        }
        for (uint32_t i = 0; i < count; ++i) {
            piece *p = &j->pieces[taken[i]];
            CHECK(p->steps > 0U);
            p->steps -= 1U;
            p->done += 1U;
            j->relay.pieces[taken[i]].left = p->steps;
            j->relay.pieces[taken[i]].gate = (p->steps == 1U) ? &j->gate : NULL;
        }
        tit_relay_give(&j->relay, taken, count);
    }
}

static void check(uint32_t threads, uint32_t count, uint32_t round) {
    tit_pool *pool = (threads > 1U) ? tit_pool_open(threads, threads, NULL) : NULL;
    tit_relay_piece pieces[PIECES];
    job j = {.open_at = 1U, .fail_at = (round % 10U == 9U) ? round / 2U : 0U};
    memset(pieces, 0, sizeof pieces);
    for (uint32_t i = 0; i < count; ++i) {
        j.pieces[i].steps = (round % 3U == 0U) ? LONGEST : 1U + (i * 7U + round) % LONGEST;
        pieces[i].left = j.pieces[i].steps;
        pieces[i].kind = (round % 2U == 0U) ? 0U : i % 3U;
    }
    j.relay = (tit_relay){.pieces = pieces, .count = count, .threads = threads, .keeps = round % 5U == 4U};
    tit_relay_open(&j.relay);
    if (pool != NULL) {
        tit_pool_run(pool, count, help, &j);
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            help(&j, 0U, i);
        }
    }
    tit_relay_close(&j.relay);
    for (uint32_t i = 0; i < count && j.fail_at == 0U; ++i) {
        CHECK(j.pieces[i].steps == 0U && pieces[i].state == TIT_RELAY_DONE);
    }
    tit_pool_close(pool);
}

int main(void) {
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        check(1U + round % 8U, round % (PIECES + 1U), round);
    }
    return 0;
}
