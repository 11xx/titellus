#include "colours.h"

#include <string.h>

#include "check.h"

/* Rows of values, looked up several at a time, have to get the numbers and the uses that they get one by one. */
enum {
    ROUNDS = 400,
    MOST_IN_ROW = 90,
    ROWS = 40,
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

/* One of so many values, all of which have some bits, 0 and the largest one among them. */
static uint32_t draw_value(uint32_t *random, uint32_t most) {
    const uint32_t i = next(random) % most;
    return (i == 0U) ? 0U : (i == 1U) ? UINT32_MAX : i * 0x01010103U;
}

static void check_rows(uint32_t *random, uint32_t most) {
    tit_colours one;
    tit_colours all;
    CHECK(tit_colours_open(&one) && tit_colours_open(&all));
    for (uint32_t row = 0; row < ROWS; ++row) {
        const uint32_t count = next(random) % (MOST_IN_ROW + 1U);
        const uint32_t uses = 1U + next(random) % 3U;
        uint32_t values[MOST_IN_ROW + 1];
        uint16_t numbers[MOST_IN_ROW + 1];
        for (uint32_t i = 0; i < count; ++i) {
            values[i] = draw_value(random, most);
        }
        numbers[count] = 12345U; /* behind a row nothing may change */
        CHECK(tit_colours_add_row(&all, values, count, uses, numbers) && numbers[count] == 12345U);
        for (uint32_t i = 0; i < count; ++i) {
            CHECK(tit_colours_add(&one, values[i], uses) == numbers[i]);
        }
    }
    CHECK(one.count == all.count && memcmp(one.values, all.values, one.count * sizeof *one.values) == 0 &&
          memcmp(one.uses, all.uses, one.count * sizeof *one.uses) == 0);
    tit_colours_close(&one);
    tit_colours_close(&all);
}

int main(void) {
    uint32_t random = 3;
    for (uint32_t i = 0; i < ROUNDS; ++i) {
        check_rows(&random, 2U + (1U << i % 13U));
    }
    return 0;
}
