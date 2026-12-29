#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"

/*
 * Writes pages of ever new kinds and sizes, with limits for memory that cut them into slices or do not, and compares
 * what comes back: search_write FIRST SECONDS begins with the page of that number. "make search" runs it with the
 * sanitizers on. Unlike the tests it finds something else each time that it is given another number.
 */
enum {
    MOST_WIDTH = 2400,
    MOST_HEIGHT = 5000,
    NARROW_WIDTH = 700, /* of the tallest pages */
    NARROW_HEIGHT = 30000,
    MOST_GLYPH = 40,
    WHOLE_BYTES = 64, /* a pixel: with more memory than about that a page is written whole */
    BYTES = 4,
};

typedef struct dice {
    uint64_t state;
} dice;

static uint32_t roll(dice *d, uint32_t sides) {
    d->state = d->state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)((d->state >> 33U) % sides);
}

/* A size up to so many, small ones as often as large ones. */
static uint32_t roll_size(dice *d, uint32_t most) {
    const uint32_t bits = 32U - (uint32_t)__builtin_clz(most);
    const uint32_t size = roll(d, 1U << (1U + roll(d, bits)));
    return 1U + size % most;
}

/* What the text of a page is like. */
typedef struct text_style {
    uint32_t glyphs; /* different ones */
    uint32_t glyph_width;
    uint32_t glyph_height;
    uint32_t density; /* one pixel in so many is ink */
    uint32_t gap;
    uint32_t line; /* rows from one to the next */
    uint32_t inks;
    uint32_t odd; /* one glyph in so many comes nowhere else */
} text_style;

/* Of rich pages the text has very many letters, few of them twice. */
static text_style roll_style(dice *d, bool is_rich) {
    text_style t = {
        .glyphs = is_rich ? 5000U + roll(d, 100000U) : roll_size(d, 60000U),
        .glyph_width = is_rich ? 4U + roll(d, 20U) : 1U + roll_size(d, MOST_GLYPH - 1U),
        .glyph_height = is_rich ? 6U + roll(d, 20U) : 1U + roll_size(d, MOST_GLYPH - 1U),
        .density = 1U + roll(d, 6U),
        .gap = roll(d, 5U),
        .inks = roll_size(d, 200U),
        .odd = (is_rich && roll(d, 2U) == 0U) ? 1U : 1U + roll_size(d, 1000U),
    };
    t.line = t.glyph_height + roll(d, 12U);
    return t;
}

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 16U) * 0x7FEB352DU;
    v = (v ^ v >> 15U) * 0x846CA68BU;
    return v ^ v >> 16U;
}

static void draw_text(uint32_t *pixels, uint32_t width, uint32_t top, uint32_t rows, const text_style *t, dice *d) {
    for (uint32_t y = 0; y + t->glyph_height <= rows; y += t->line) {
        const uint32_t ink = mix(roll(d, t->inks) + 7U) | 0xFF000000U;
        uint32_t x = roll(d, 40U);
        while (x + t->glyph_width <= width && roll(d, 200U) != 0U) {
            const uint32_t glyph = (roll(d, t->odd) == 0U) ? 100000U + roll(d, 1U << 30U) : roll(d, t->glyphs);
            for (uint32_t i = 0; i < t->glyph_width * t->glyph_height; ++i) {
                const uint32_t v = mix(glyph * 2039U + i);
                if (v % t->density == 0U) {
                    pixels[(size_t)(top + y + i / t->glyph_width) * width + x + i % t->glyph_width] = ink;
                }
            }
            x += t->glyph_width + t->gap + ((roll(d, 6U) == 0U) ? 9U : 0U);
        }
    }
}

/* Puts a page of the tests somewhere. */
static void draw_other(uint32_t *pixels, uint32_t width, uint32_t top, uint32_t rows, dice *d) {
    titellus_picture other = draw_page(roll(d, 1U << 30U), 900U);
    const uint32_t left = roll(d, width);
    for (uint32_t y = 0; y < rows && y < other.height; ++y) {
        for (uint32_t x = 0; x < other.width && left + x < width; ++x) {
            uint8_t rgba[BYTES];
            page_pixel(&other, x, y, rgba);
            rgba[3] = UINT8_MAX;
            memcpy(&pixels[(size_t)(top + y) * width + left + x], rgba, sizeof rgba);
        }
    }
    free((void *)(uintptr_t)other.pixels);
}

/* A tall page of stretches, each with a ground, text or something else on it. */
static titellus_picture draw_tall(dice *d) {
    const bool is_rich = roll(d, 8U) == 0U;
    const uint32_t most_width = is_rich ? NARROW_WIDTH : MOST_WIDTH;
    const uint32_t most_height = is_rich ? NARROW_HEIGHT : MOST_HEIGHT;
    const uint32_t width = is_rich ? most_width / 3U + roll(d, most_width / 2U) : roll_size(d, most_width);
    const uint32_t height = is_rich ? most_height / 3U + roll(d, most_height / 2U) : roll_size(d, most_height);
    uint32_t *pixels = malloc((size_t)width * height * sizeof *pixels);
    CHECK(pixels != NULL);
    text_style style = roll_style(d, is_rich);
    for (uint32_t top = 0; top < height;) {
        const uint32_t left = height - top;
        const uint32_t wanted = is_rich ? NARROW_HEIGHT : roll_size(d, MOST_HEIGHT);
        const uint32_t rows = (wanted < left) ? wanted : left;
        const uint32_t ground = (roll(d, 3U) == 0U) ? mix(roll(d, 50U)) | 0xFF000000U : UINT32_MAX;
        for (size_t i = (size_t)top * width; i < (size_t)(top + rows) * width; ++i) {
            pixels[i] = ground;
        }
        style = (roll(d, 3U) == 0U) ? roll_style(d, is_rich) : style;
        if (is_rich || roll(d, 4U) != 0U) {
            draw_text(pixels, width, top, rows, &style, d);
        }
        for (uint32_t i = roll(d, 3U); i > 0U; --i) {
            draw_other(pixels, width, top, rows, d);
        }
        top += rows;
    }
    if (roll(d, 6U) == 0U) { /* partly clear */
        for (uint32_t i = 0; i < width * roll(d, height); ++i) {
            pixels[i] = (pixels[i] & 0xFFFFFFU) | (mix(i / 77U) & 255U) << 24U;
        }
    }
    return (titellus_picture){.pixels = (const uint8_t *)pixels,
                              .stride = (size_t)width * BYTES,
                              .width = width,
                              .height = height,
                              .layout = (roll(d, 2U) == 0U) ? TITELLUS_RGBA : TITELLUS_BGRX};
}

static void compare(const titellus_picture *p, const uint8_t *pixels, uint32_t number) {
    for (uint32_t y = 0; y < p->height; ++y) {
        for (uint32_t x = 0; x < p->width; ++x) {
            uint8_t a[BYTES];
            uint8_t b[BYTES];
            const titellus_picture back = {
                .pixels = pixels, .stride = (size_t)p->width * BYTES, .layout = TITELLUS_RGBA};
            page_pixel(p, x, y, a);
            page_pixel(&back, x, y, b);
            if (memcmp(a, b, sizeof a) != 0) {
                printf("page %u differs at %u, %u\n", number, x, y);
                exit(EXIT_FAILURE);
            }
        }
    }
}

static void try_page(uint32_t number) {
    dice d = {.state = (uint64_t)number * UINT64_C(0x9E3779B97F4A7C15)};
    const titellus_picture page = (roll(&d, 5U) == 0U) ? draw_page(number, 1500U) : draw_tall(&d);
    titellus_options options = {.threads = 1U + roll(&d, 4U)};
    if (roll(&d, 2U) == 0U) {
        options.memory = (size_t)1 << (16U + roll(&d, 10U));
    } else if (roll(&d, 2U) == 0U) { /* nearly enough for all of it, so that slices are many and leaves large */
        options.memory = (size_t)page.width * page.height * (1U + roll(&d, WHOLE_BYTES));
    }
    uint8_t *file = NULL;
    size_t size = 0;
    const titellus_status status = titellus_write(&page, &options, &file, &size);
    if (status != TITELLUS_OK) {
        printf("page %u is not written: %s\n", number, titellus_status_text(status));
        exit(EXIT_FAILURE);
    }
    uint8_t *pixels = malloc((size_t)page.width * page.height * BYTES);
    CHECK(pixels != NULL);
    const titellus_options reading = {.threads = options.threads};
    const titellus_status read = titellus_read(file, size, &reading, TITELLUS_RGBA, pixels, (size_t)page.width * BYTES);
    if (read != TITELLUS_OK) {
        printf("page %u is not read: %s\n", number, titellus_status_text(read));
        exit(EXIT_FAILURE);
    }
    compare(&page, pixels, number);
    free(pixels);
    titellus_free(file);
    free((void *)(uintptr_t)page.pixels);
}

int main(int argc, char **argv) {
    const uint32_t first = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 10) : 1U;
    const long seconds = (argc > 2) ? strtol(argv[2], NULL, 10) : 10;
    const time_t end = time(NULL) + seconds;
    uint32_t number = first;
    do {
        try_page(number++);
    } while (time(NULL) < end);
    printf("%u pages from %u on\n", number - first, first);
    return EXIT_SUCCESS;
}
