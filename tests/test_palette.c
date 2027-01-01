#include "palette.h"

#include <string.h>

#include "check.h"
#include "memory.h"
#include "numbers.h"

/* The symbols of palettes of all sizes, which are made many at a time, against those of one colour after the other. */
enum {
    ROUNDS = 300,
    MOST = 700, /* colours */
    CHANNELS = 4,
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

static int32_t middle_of(int32_t a, int32_t b, int32_t c) {
    const int32_t low = (a < b) ? a : b;
    const int32_t high = (a < b) ? b : a;
    return (c < low) ? low : (c > high) ? high : c;
}

static void push_plainly(tit_symbols *s, const int32_t *palette, uint32_t colours, uint32_t channels) {
    for (uint32_t i = 0; i < colours * channels; ++i) {
        const uint32_t c = i / colours;
        const int32_t *at = palette + i;
        const int32_t left = (i % colours > 0U) ? at[-1] : 0;
        uint32_t context = 2U * ((c < 2U) ? c : 2U);
        int32_t guess = left;
        if (c > 0U) {
            const int32_t up = *(at - colours);
            const int32_t up_left = (i % colours > 0U) ? *(at - colours - 1) : up;
            guess = (i % colours > 0U) ? middle_of(left, up, left + up - up_left) : up;
            context += (up == up_left) ? 1U : 0U;
        }
        tit_push(s, context, tit_indexed_config, tit_pack_signed(*at - guess));
    }
}

static void check_palette(uint32_t *random, uint32_t colours, uint32_t channels, uint32_t bits) {
    static tit_counts counts[2];
    static int32_t palette[MOST * CHANNELS];
    memset(counts, 0, sizeof counts);
    for (uint32_t i = 0; i < colours * channels; ++i) {
        const bool is_same = i > 0U && next(random) % 3U == 0U;
        palette[i] = is_same ? palette[i - 1U] : (int32_t)(next(random) % (2U << bits)) - (int32_t)(1U << bits);
    }
    tit_symbols all = {.counts = &counts[0]};
    tit_symbols one = {.counts = &counts[1]};
    CHECK(tit_push_palette(&all, palette, colours, channels) && tit_symbols_reserve(&one, (size_t)colours * channels));
    push_plainly(&one, palette, colours, channels);
    CHECK(all.count == (size_t)colours * channels);
    CHECK(all.count == 0U || memcmp(all.items, one.items, all.count * sizeof *all.items) == 0);
    CHECK(memcmp(&counts[0], &counts[1], sizeof counts[0]) == 0);
    tit_drop(all.items);
    tit_drop(one.items);
}

int main(void) {
    uint32_t random = 5;
    for (uint32_t i = 0; i < ROUNDS; ++i) {
        const uint32_t colours = (i < 20U) ? i : next(&random) % (MOST + 1U);
        check_palette(&random, colours, 1U + i % CHANNELS, (i % 5U == 4U) ? 16U : 1U + i % 9U);
    }
    return 0;
}
