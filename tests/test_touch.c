#include "read_touch.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pool.h"

enum {
    ROWS = 700,
    PAGE = 1 << 21,
    THREADS = 6,
};

typedef struct filling {
    tit_touch *touch;
    uint8_t *origin;
    ptrdiff_t step;
    uint32_t rows;
    size_t width;
} filling;

/* Writes a row, as soon as it may, that no zero may fall on afterwards. */
static void fill_row(void *context, uint32_t worker, uint32_t index) {
    const filling *f = context;
    (void)worker;
    if (index % 5U == 0U) {
        (void)tit_touch_next(f->touch);
    }
    tit_touch_rows(f->touch, index, index + 1U);
    CHECK(tit_touch_state(f->touch, index, index + 1U) == TIT_PAGE_READY);
    memset(f->origin + (ptrdiff_t)index * f->step, 7, f->width);
}

/* Fills some rows with several threads, while one goes ahead, and looks at each byte. */
static void check_filling(uint8_t *memory, ptrdiff_t step, uint32_t rows, size_t width) {
    tit_guard guard;
    tit_guard_init(&guard, SIZE_MAX, NULL);
    const size_t length = (size_t)((step < 0) ? -step : step);
    filling f = {
        .origin = (step < 0) ? memory + (rows - 1U) * length : memory, .step = step, .rows = rows, .width = width};
    memset(memory, 1, (rows - 1U) * length + width);
    f.touch = tit_touch_open(&guard, f.origin, step, rows);
    CHECK(f.touch != NULL);
    for (uint32_t y = 1; y < rows; ++y) {
        const uint32_t page = tit_touch_page(f.touch, y);
        const uint32_t before = tit_touch_page(f.touch, y - 1U);
        const bool is_same = (uintptr_t)(f.origin + (ptrdiff_t)y * step) / PAGE ==
                             (uintptr_t)(f.origin + (ptrdiff_t)(y - 1U) * step) / PAGE;
        CHECK(page == before + (is_same ? 0U : 1U));
    }
    tit_pool *pool = tit_pool_open(THREADS, THREADS, NULL);
    CHECK(pool != NULL);
    tit_pool_run(pool, rows, fill_row, &f);
    tit_pool_close(pool);
    CHECK(tit_touch_state(f.touch, 0U, rows) == TIT_PAGE_READY);
    CHECK(!tit_touch_next(f.touch));
    for (uint32_t y = 0; y < rows; ++y) {
        for (size_t x = 0; x < width; ++x) {
            CHECK(memory[y * length + x] == 7U);
        }
        CHECK(y + 1U == rows || width == length || memory[y * length + width] == 1U);
    }
    tit_touch_close(&guard, f.touch);
}

static void check_order(uint8_t *memory) {
    tit_guard guard;
    tit_guard_init(&guard, SIZE_MAX, NULL);
    tit_touch *touch = tit_touch_open(&guard, memory, PAGE / 4, 16U);
    CHECK(touch != NULL && tit_touch_state(touch, 0U, 16U) == TIT_PAGE_NEW);
    CHECK(tit_touch_next(touch) && tit_touch_state(touch, 0U, 1U) == TIT_PAGE_READY);
    CHECK(tit_touch_state(touch, 15U, 16U) == TIT_PAGE_NEW);
    tit_touch_rows(touch, 15U, 16U);
    CHECK(tit_touch_state(touch, 15U, 16U) == TIT_PAGE_READY && tit_touch_state(touch, 0U, 16U) == TIT_PAGE_NEW);
    tit_touch_stop(touch);
    CHECK(!tit_touch_next(touch));
    tit_touch_close(&guard, touch);
    tit_touch_rows(NULL, 0U, 1U);
    CHECK(!tit_touch_next(NULL) && tit_touch_state(NULL, 0U, 1U) == TIT_PAGE_READY);
    tit_guard_init(&guard, 1U, NULL);
    CHECK(tit_touch_open(&guard, memory, 1, 1U) == NULL && tit_guard_status(&guard) == TITELLUS_TOO_LARGE);
}

int main(void) {
    static const size_t steps[] = {4, 1000, 9001, 70000};
    uint8_t *memory = malloc((size_t)ROWS * 70000U + PAGE);
    CHECK(memory != NULL);
    check_order(memory);
    for (uint32_t i = 0; i < sizeof steps / sizeof *steps; ++i) {
        for (uint32_t odd = 0; odd < 3U; ++odd) {
            check_filling(memory + odd * 12345U, (ptrdiff_t)steps[i], ROWS, steps[i] - odd);
            check_filling(memory + odd * 12345U, -(ptrdiff_t)steps[i], ROWS, steps[i] - odd);
        }
    }
    /* Rows that are longer than a page, and lie further apart. */
    check_filling(memory + 5, 3 * PAGE + 100, 5U, PAGE + 9U);
    check_filling(memory + 5, -(3 * PAGE + 100), 5U, PAGE + 9U);
    free(memory);
    return 0;
}
