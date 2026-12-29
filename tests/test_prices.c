#include "prices.h"

#include <stdbool.h>
#include <stdlib.h>

#include "cells.h"
#include "check.h"

/* Rows of all widths up to a few vectors, priced at once, have to take what their cells take one by one. */
enum {
    ROUNDS = 20000,
    MOST_WIDTH = 41,
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

/* Often the same as a neighbour, sometimes near it, and else any cell with its signs. */
static uint32_t draw_cell(uint32_t *random, uint32_t neighbour) {
    const uint32_t kind = next(random) % 8U;
    const uint32_t any = next(random) << 14U ^ next(random);
    return ((kind < 4U) ? neighbour : (kind < 6U) ? neighbour ^ (any & 0xC0603U) : any) & 0x7FFFFFFU;
}

static void check_row(uint32_t *random, uint32_t width, bool has_above) {
    /* Without room behind what may be loaded, so that a sanitizer sees more than that. */
    uint32_t *row = malloc((width + TIT_CELLS_LOADED) * sizeof *row);
    uint32_t *above = malloc((width + TIT_CELLS_LOADED) * sizeof *above);
    CHECK(row != NULL && above != NULL);
    const uint32_t up_left = has_above ? draw_cell(random, 0U) : 0U;
    const uint32_t left = draw_cell(random, up_left);
    for (uint32_t x = 0; x < width + TIT_CELLS_LOADED; ++x) {
        above[x] = has_above ? draw_cell(random, (x > 0U) ? above[x - 1U] : up_left) : 0U;
        const uint32_t before = (x > 0U) ? row[x - 1U] : left;
        row[x] = draw_cell(random, (next(random) % 2U == 0U) ? above[x] : before);
    }
    tit_row_price known = {0};
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t l = (x > 0U) ? row[x - 1U] : left;
        const uint32_t ul = (x > 0U) ? above[x - 1U] : up_left;
        known.sum += tit_price_change(row[x], l, above[x], ul);
        known.evens += (row[x] == l && row[x] == above[x] && row[x] == ul) ? 1U : 0U;
    }
    const tit_row_price price = tit_price_row(row, has_above ? above : NULL, width, left, up_left);
    CHECK(price.sum == known.sum && price.evens == known.evens);
    free(row);
    free(above);
}

int main(void) {
    uint32_t random = 1;
    for (uint32_t i = 0; i < ROUNDS; ++i) {
        check_row(&random, 1U + i % MOST_WIDTH, i % 3U != 0U);
    }
    return 0;
}
