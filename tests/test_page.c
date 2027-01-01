#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"
#include "page.h"

/*
 * Random pages are written and then read whole, by rows and in rectangles, in all layouts and with several numbers of
 * threads. Other pages come from the arguments: the first number, how many, and the longest side.
 */
enum {
    PAGES = 150,
    PHOTOGRAPHS = 10,
    MOST_SIDE = 900,
    RECTANGLES = 6,
    ROWS_AT_ONCE = 100,
};

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

static uint32_t layout_bytes(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

/* Compares what was read with the page. Bytes between the rows have to stay as they were. */
static void check_pixels(const titellus_picture *page, titellus_rectangle r, titellus_layout layout,
                         const uint8_t *pixels, size_t stride) {
    const uint32_t bytes = layout_bytes(layout);
    const bool is_bgr = layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
    const bool has_alpha = layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
    for (uint32_t y = 0; y < r.height; ++y) {
        const uint8_t *row = pixels + y * stride;
        for (uint32_t x = 0; x < r.width; ++x) {
            uint8_t rgba[4];
            page_pixel(page, r.left + x, r.top + y, rgba);
            const uint8_t want[4] = {rgba[is_bgr ? 2 : 0], rgba[1], rgba[is_bgr ? 0 : 2], has_alpha ? rgba[3] : 255U};
            CHECK(memcmp(want, row + (size_t)x * bytes, bytes) == 0);
        }
        for (size_t i = (size_t)r.width * bytes; i < stride; ++i) {
            CHECK(row[i] == 0xA5U);
        }
    }
}

static void check_part(titellus_reader *reader, const titellus_picture *page, titellus_rectangle r, uint32_t *random) {
    const titellus_layout layout = (titellus_layout)(next(random) % 5U);
    const size_t stride = (size_t)r.width * layout_bytes(layout) + next(random) % 3U * 7U;
    uint8_t *pixels = malloc(stride * r.height);
    CHECK(pixels != NULL);
    memset(pixels, 0xA5, stride * r.height);
    CHECK(titellus_reader_read(reader, r, layout, pixels, stride) == TITELLUS_OK);
    check_pixels(page, r, layout, pixels, stride);
    free(pixels);
}

/* Frees the page. */
static void check_page(uint32_t seed, titellus_picture page) {
    uint32_t random = seed;
    uint8_t *file;
    size_t size;
    const titellus_options writing = {.threads = 2};
    const titellus_options reading = {.threads = 1U + seed % 5U};
    CHECK(titellus_write(&page, &writing, &file, &size) == TITELLUS_OK);
    titellus_reader *reader;
    CHECK(titellus_reader_open(file, size, &reading, &reader) == TITELLUS_OK);
    for (uint32_t i = 0; i < RECTANGLES; ++i) {
        titellus_rectangle r = {.left = next(&random) % page.width, .top = next(&random) % page.height};
        r.width = 1U + next(&random) % (page.width - r.left);
        r.height = 1U + next(&random) % (page.height - r.top);
        check_part(reader, &page, r, &random);
    }
    if (seed % 4U == 0U) {
        for (uint32_t y = 0; y < page.height; y += ROWS_AT_ONCE) {
            const uint32_t rest = page.height - y;
            const uint32_t rows = (rest < ROWS_AT_ONCE) ? rest : ROWS_AT_ONCE;
            check_part(reader, &page, (titellus_rectangle){.top = y, .width = page.width, .height = rows}, &random);
        }
    }
    titellus_reader_close(reader);
    CHECK(titellus_reader_open(file, size, &reading, &reader) == TITELLUS_OK);
    check_part(reader, &page, (titellus_rectangle){.width = page.width, .height = page.height}, &random);
    titellus_reader_close(reader);
    titellus_free(file);
    free((void *)(uintptr_t)page.pixels);
}

/* A region fills a page if it leaves out one pixel in 32 at most, and only if there is no other. */
static void check_filled(void) {
    enum { SIDE = 640, LEFT_OUT = SIDE / 32 };
    tit_region regions[2] = {{.width = SIDE, .height = SIDE}, {.width = 1, .height = 1}};
    tit_page page = {.view = {.width = SIDE, .height = SIDE}, .regions = {.items = regions, .count = 1}};
    CHECK(tit_page_is_filled(&page));
    regions[0].width = SIDE - LEFT_OUT;
    CHECK(tit_page_is_filled(&page));
    regions[0].width = SIDE - LEFT_OUT - 1;
    CHECK(!tit_page_is_filled(&page));
    regions[0].width = SIDE - 1;
    page.regions.count = 2;
    CHECK(!tit_page_is_filled(&page));
    page.regions.count = 0;
    CHECK(!tit_page_is_filled(&page));
}

int main(int count, char **arguments) {
    const uint32_t first = (count > 1) ? (uint32_t)strtoul(arguments[1], NULL, 10) : 1U;
    const uint32_t pages = (count > 2) ? (uint32_t)strtoul(arguments[2], NULL, 10) : PAGES;
    const uint32_t most_side = (count > 3) ? (uint32_t)strtoul(arguments[3], NULL, 10) : MOST_SIDE;
    const uint32_t photographs = (count > 4) ? (uint32_t)strtoul(arguments[4], NULL, 10) : PHOTOGRAPHS;
    check_filled();
    for (uint32_t i = 0; i < pages; ++i) {
        if (pages > PAGES) {
            fprintf(stderr, "\r%u", first + i);
        }
        check_page(first + i, draw_page(first + i, most_side));
    }
    for (uint32_t i = 0; i < photographs; ++i) {
        check_page(first + i, draw_photograph(first + i, 2U * MOST_SIDE));
    }
    if (pages > PAGES) {
        fprintf(stderr, "\n");
    }
    return 0;
}
