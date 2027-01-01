#include "shared_palette.h"

#include <stdlib.h>

#include "check.h"
#include "memory.h"

/* Lists of colours with many or few greens and reds are joined, and then each key has to be found where it is. */
enum {
    ROUNDS = 120,
    LISTS = 6,
    MOST = 900, /* keys in a list */
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

/* A value from -256 up to 767, which is all that a channel of a key holds, out of a range of 1 << bits. */
static int32_t draw_value(uint32_t *random, uint32_t bits, uint32_t least) {
    return (int32_t)(least + next(random) % (1U << bits)) - 256;
}

static int compare(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a;
    const uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void check_lists(tit_pool *pool, uint32_t *random) {
    static uint64_t keys[LISTS][MOST];
    static uint32_t places[MOST];
    tit_key_list lists[LISTS];
    uint32_t bits[3];
    uint32_t least[3];
    for (uint32_t c = 0; c < 3U; ++c) {
        bits[c] = next(random) % 11U;
        least[c] = next(random) % ((1U << 10U) - (1U << bits[c]) + 1U);
    }
    for (uint32_t i = 0; i < LISTS; ++i) {
        lists[i] = (tit_key_list){.keys = keys[i], .count = next(random) % (MOST + 1U)};
        for (uint32_t k = 0; k < lists[i].count; ++k) {
            const int32_t red = draw_value(random, bits[0], least[0]);
            const int32_t green = draw_value(random, bits[1], least[1]);
            keys[i][k] = tit_colour_key(red, green, draw_value(random, bits[2], least[2]), (int32_t)next(random) % 3);
        }
        if (i % 2U == 0U) {
            qsort(keys[i], lists[i].count, sizeof keys[i][0], compare);
        }
    }
    tit_shared_palette p;
    CHECK(tit_join_palettes(&p, pool, lists, LISTS));
    for (uint32_t k = 1; k < p.count; ++k) {
        CHECK(p.keys[k - 1U] < p.keys[k]);
    }
    for (uint32_t i = 0; i < LISTS; ++i) {
        tit_find_places(&p, keys[i], lists[i].count, places);
        for (uint32_t k = 0; k < lists[i].count; ++k) {
            CHECK(places[k] < p.count && p.keys[places[k]] == keys[i][k]);
        }
    }
    tit_drop_palette(&p);
}

int main(void) {
    uint32_t random = 11;
    tit_pool *pool = tit_pool_open(3U, 3U, NULL);
    CHECK(pool != NULL);
    for (uint32_t i = 0; i < ROUNDS; ++i) {
        check_lists(pool, &random);
    }
    tit_pool_close(pool);
    return 0;
}
