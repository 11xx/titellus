#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "memory.h"
#include "pool.h"
#include "symbols.h"

/*
 * Streams of all lengths, written side by side, have to get the bytes that they get one by one. Some numbers are as far
 * apart as copies in the largest groups reach.
 */
enum {
    MOST_STREAMS = 40,
    MOST_SYMBOLS = 700,
    LONG = 15000, /* symbols, for which room is made again and again */
    CONTEXTS = 9,
    ROUNDS = 60,
    SPARE = 16, /* bytes of a stream before its symbols */
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

/* Numbers of all sizes up to those of the most bits, small ones most often. */
static uint32_t draw_number(uint32_t *random, uint32_t most_bits) {
    const uint32_t bits = (next(random) % 4U == 0U) ? next(random) % (most_bits + 1U) : next(random) % 3U;
    return next(random) & ((1U << bits) - 1U);
}

static void fill(tit_symbols *s, tit_counts *counts, uint32_t *random, uint32_t most_bits) {
    *s = (tit_symbols){.counts = counts};
    static const uint32_t most[8] = {12U,          12U,          MOST_SYMBOLS, MOST_SYMBOLS,
                                     MOST_SYMBOLS, MOST_SYMBOLS, MOST_SYMBOLS, LONG};
    const uint32_t count = next(random) % most[next(random) % 8U];
    CHECK(tit_symbols_reserve(s, count));
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t context = next(random) % CONTEXTS;
        tit_push(s, context, tit_distance_config, (context == 0U) ? 0U : draw_number(random, most_bits));
    }
}

static void start(tit_bits *out, uint32_t index) {
    *out = (tit_bits){0};
    CHECK(tit_bits_reserve(out, SPARE));
    tit_put(out, 1U, index % 8U);
}

static void check_streams(tit_pool *pool, uint32_t *random, uint32_t count, uint32_t most_bits) {
    static tit_counts counts;
    tit_symbols symbols[MOST_STREAMS];
    const tit_symbols *list[MOST_STREAMS];
    tit_bits together[MOST_STREAMS];
    tit_bits *out[MOST_STREAMS];
    memset(&counts, 0, sizeof counts);
    for (uint32_t i = 0; i < count; ++i) {
        fill(&symbols[i], &counts, random, most_bits);
        list[i] = &symbols[i];
        start(&together[i], i);
        out[i] = &together[i];
    }
    tit_codes codes;
    tit_bits front = {0};
    const tit_stream_kind kind = {.config = tit_distance_config, .contexts = 1U};
    CHECK(tit_group_contexts(&codes, &counts, CONTEXTS, false));
    CHECK(tit_put_codes(&front, pool, &codes, &counts, CONTEXTS, &kind, NULL));
    CHECK(tit_put_all_streams(pool, out, &codes, list, count));
    for (uint32_t i = 0; i < count; ++i) {
        tit_bits alone;
        start(&alone, i);
        CHECK(tit_put_symbols(&alone, &codes, &symbols[i]));
        tit_align(&alone);
        tit_align(&together[i]);
        CHECK(alone.len == together[i].len && memcmp(alone.data, together[i].data, alone.len) == 0);
        tit_drop(alone.data);
        tit_drop(together[i].data);
        tit_drop(symbols[i].items);
    }
    tit_drop(front.data);
    tit_free_codes(&codes);
}

int main(void) {
    for (uint32_t threads = 1; threads <= 4U; threads += 3U) {
        uint32_t random = 7;
        tit_pool *pool = tit_pool_open(threads, threads, NULL);
        CHECK(pool != NULL);
        for (uint32_t i = 0; i < ROUNDS; ++i) {
            check_streams(pool, &random, 1U + next(&random) % MOST_STREAMS, (i % 2U == 0U) ? 8U : 24U);
        }
        tit_pool_close(pool);
    }
    return 0;
}
