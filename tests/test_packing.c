#include "packing.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"

/* Packs random boxes and paints each into a picture of the sheet, where no two may meet. */

enum {
    LIMIT = 300,
    BOXES = 200,
    ROUNDS = 200,
    MOST_ROWS = BOXES * 60,
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

static void paint(uint8_t *sheet, const tit_box *b) {
    CHECK(b->x < LIMIT && b->width <= LIMIT - b->x && b->y <= MOST_ROWS - b->height);
    for (uint32_t y = b->y; y < b->y + b->height; ++y) {
        for (uint32_t x = b->x; x < b->x + b->width; ++x) {
            CHECK(sheet[y * LIMIT + x] == 0U);
            sheet[y * LIMIT + x] = 1U;
        }
    }
}

/* Every box touches the top, or another box above it. */
static void check_support(const uint8_t *sheet, const tit_box *b) {
    bool is_held = b->y == 0U;
    for (uint32_t x = b->x; x < b->x + b->width && !is_held; ++x) {
        is_held = sheet[(b->y - 1U) * LIMIT + x] != 0U;
    }
    CHECK(is_held);
}

static void check_round(uint32_t seed, uint8_t *sheet) {
    uint32_t random = seed;
    tit_box boxes[BOXES];
    const uint32_t count = next(&random) % (BOXES + 1U);
    const uint32_t widest = (seed % 3U == 0U) ? LIMIT : 1U + next(&random) % 60U;
    for (uint32_t i = 0; i < count; ++i) {
        boxes[i] = (tit_box){.width = 1U + next(&random) % widest, .height = 1U + next(&random) % 60U};
    }
    memset(sheet, 0, (size_t)LIMIT * MOST_ROWS);
    CHECK(tit_pack_boxes(boxes, count, LIMIT));
    for (uint32_t i = 0; i < count; ++i) {
        paint(sheet, &boxes[i]);
    }
    for (uint32_t i = 0; i < count; ++i) {
        check_support(sheet, &boxes[i]);
    }
}

int main(void) {
    uint8_t *sheet = malloc((size_t)LIMIT * MOST_ROWS);
    CHECK(sheet != NULL);
    for (uint32_t seed = 0; seed < ROUNDS; ++seed) {
        check_round(seed, sheet);
    }
    free(sheet);
    return 0;
}
