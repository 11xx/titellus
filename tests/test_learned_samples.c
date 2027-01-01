#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "learned_samples.h"

/*
 * Cuts of the questions that a learned tree may ask. Values that lie close together are counted and others are sorted,
 * so a plane and the same one with all of it multiplied have to be cut in the same places.
 */

enum {
    WIDTH = 96,
    HEIGHT = 40,
    COUNT = WIDTH * HEIGHT,
    LARGEST = 1000,
    FACTOR = 9, /* makes the values lie too far apart for counting */
};

/* Questions whose values grow with the samples. */
static const uint32_t asked = 1U << TIT_UP | 1U << TIT_LEFT | 1U << TIT_GRADIENT | 1U << TIT_LEFT_SLOPE |
                              1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE | 1U << TIT_OUTER_SLOPE;

static void take_samples(tit_learned_samples *s, const int16_t *plane, bool plain) {
    const tit_learned_plane p = {.samples = plane, .width = WIDTH, .height = HEIGHT};
    tit_learned_look *look = tit_learned_open_look(WIDTH, asked, (1U << TIT_LEARNED_PREDICTORS) - 1U);
    CHECK(look != NULL && tit_learned_open(s, COUNT, COUNT, asked, plain));
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        tit_learned_take(s, look, &(tit_learned_stretch){.plane = &p, .y = y, .count = WIDTH}, y * WIDTH);
    }
    CHECK(tit_learned_cut(s));
    tit_learned_close_look(look);
}

/* kinds is how many values there are at most. */
static void check_cuts(uint32_t kinds, bool plain) {
    int16_t *close = malloc(COUNT * sizeof *close);
    int16_t *apart = malloc(COUNT * sizeof *apart);
    CHECK(close != NULL && apart != NULL);
    uint32_t random = kinds;
    for (uint32_t i = 0; i < COUNT; ++i) {
        random = random * 1664525U + 1013904223U;
        const uint32_t kind = (random >> 8U) % kinds * ((random >> 24U) % 4U) / 3U;
        close[i] = (int16_t)(kind * LARGEST / kinds);
        apart[i] = (int16_t)(close[i] * FACTOR);
    }
    tit_learned_samples a = {0};
    tit_learned_samples b = {0};
    take_samples(&a, close, plain);
    take_samples(&b, apart, plain);
    CHECK(a.properties == b.properties);
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((a.properties >> p & 1U) == 0U) {
            continue;
        }
        CHECK(a.cut_counts[p] > 0U && a.cut_counts[p] == b.cut_counts[p]);
        for (uint32_t i = 0; i < a.cut_counts[p]; ++i) {
            CHECK(a.cuts[p][i] * FACTOR == b.cuts[p][i] && (i == 0U || a.cuts[p][i - 1U] < a.cuts[p][i]));
        }
        for (uint32_t i = 0; i < COUNT; ++i) {
            CHECK(a.records[i].steps[p] == b.records[i].steps[p] && a.records[i].steps[p] <= a.cut_counts[p]);
        }
    }
    tit_learned_close(&a);
    tit_learned_close(&b);
    free(close);
    free(apart);
}

int main(void) {
    static const uint32_t kinds[] = {1U, 2U, 5U, 31U, 32U, 200U, LARGEST};
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; ++i) {
        check_cuts(kinds[i], false);
        check_cuts(kinds[i], true);
    }
    return 0;
}
