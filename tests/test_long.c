#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"

/*
 * Long pages, which are written in slices, and short ones that a limit for memory makes long. The file must not depend
 * on threads or on where the rows come from, parts of it are read by themselves, and writing ends in good order
 * wherever it is stopped.
 */
enum {
    WIDTH = 330,
    LINE = 20, /* rows */
    GLYPHS = 60,
    GLYPH_SIDE = 12,
    CHANNELS = 4,
    RANDOM_PAGES = 40,
    LITTLE_MEMORY = 1 << 20,
    PARTS = 24,
    DAMAGED_FILES = 2000,
};

typedef enum page_kind {
    PAGE_TEXT,
    PAGE_MIXED, /* text, photographs, maps and lines all the way down */
    PAGE_CLEAR, /* the same with a soft edge */
    PAGE_NOISE, /* colours that never come twice, as rules and spots on an even ground */
    PAGE_KINDS,
} page_kind;

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 16U) * 0x7FEB352DU;
    v = (v ^ v >> 15U) * 0x846CA68BU;
    return v ^ v >> 16U;
}

static void put(uint8_t *to, uint32_t red, uint32_t green, uint32_t blue) {
    to[0] = (uint8_t)red;
    to[1] = (uint8_t)green;
    to[2] = (uint8_t)blue;
}

/* Lines of letters that are made of a few strokes each, from few or ever new ones. */
static void draw_text(uint8_t *pixels, uint32_t y, uint32_t seed) {
    const uint32_t line = y / LINE;
    const uint32_t row = y % LINE;
    if (row < 3U || row >= 3U + GLYPH_SIDE || line % 9U == 8U) {
        return;
    }
    for (uint32_t x = 10; x + 20U < WIDTH; ++x) {
        const uint32_t cell = (x - 10U) / GLYPH_SIDE;
        const uint32_t column = (x - 10U) % GLYPH_SIDE;
        const uint32_t pick = mix(seed + line * 977U + cell);
        const uint32_t glyph = (pick % 40U == 0U) ? 1000U + pick % 5000U : pick % GLYPHS;
        const uint32_t shape = mix(glyph + 5U);
        const bool is_stroke = column == 1U + shape % 8U || row - 3U == (shape >> 8U) % GLYPH_SIDE ||
                               (column + row) % GLYPH_SIDE == (shape >> 16U) % GLYPH_SIDE;
        if (pick % 7U != 0U && column < GLYPH_SIDE - 2U && is_stroke) {
            put(pixels + (size_t)x * CHANNELS, 20U + shape % 3U * 60U, 30U, 40U);
        }
    }
}

static void draw_row(uint8_t *pixels, uint32_t y, page_kind kind) {
    memset(pixels, UINT8_MAX, (size_t)WIDTH * CHANNELS);
    const uint32_t place = y % 700U;
    const uint32_t seed = y / 700U;
    if (kind == PAGE_NOISE) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint32_t v = mix(y * 4096U + ((y % 3U == 0U) ? 0U : x / 40U));
            if (y % 3U == 0U || x % 40U < 2U) {
                put(pixels + (size_t)x * CHANNELS, v & 255U, v >> 8U & 255U, v >> 16U & 255U);
            }
        }
        return;
    }
    if (kind == PAGE_TEXT || place < 300U || place >= 620U) {
        draw_text(pixels, y, 1U);
    } else {
        for (uint32_t x = 30; x < 300U; ++x) {
            const uint32_t v = mix(y * 4096U + x);
            const uint32_t field = mix((x + place) / 37U + (x + 1000U - place) / 53U * 64U + seed) % 5U;
            const uint32_t slope = (x + place / 2U) % 200U;
            if (place < 440U) {
                put(pixels + (size_t)x * CHANNELS, slope + v % 9U, 200U - slope / 2U + (v >> 8U) % 9U, 90U + v % 5U);
            } else if (place >= 460U) {
                put(pixels + (size_t)x * CHANNELS, 150U + field * 20U, 220U - field * 9U, 170U + field * 5U);
            }
        }
    }
    for (uint32_t x = 0; kind == PAGE_CLEAR && x < 16U; ++x) {
        pixels[(size_t)x * CHANNELS + 3U] = (uint8_t)(x * 16U);
        pixels[(size_t)(WIDTH - 1U - x) * CHANNELS + 3U] = (uint8_t)(x * 16U);
    }
}

static titellus_picture draw(page_kind kind, uint32_t height) {
    uint8_t *pixels = malloc((size_t)WIDTH * CHANNELS * height);
    CHECK(pixels != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        draw_row(pixels + (size_t)y * WIDTH * CHANNELS, y, kind);
    }
    return (titellus_picture){
        .pixels = pixels,
        .stride = (size_t)WIDTH * CHANNELS,
        .width = WIDTH,
        .height = height,
        .layout = (kind == PAGE_MIXED) ? TITELLUS_BGRA : TITELLUS_RGBA,
    };
}

static size_t bytes_of(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

/* Letters that never come again, line by line, far more than are looked at together. */
static titellus_picture draw_letters(uint32_t height) {
    titellus_picture page = draw(PAGE_TEXT, height);
    uint8_t *pixels = (uint8_t *)(uintptr_t)page.pixels;
    memset(pixels, UINT8_MAX, page.stride * height);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 10; y % LINE >= 3U && y % LINE < 3U + GLYPH_SIDE && x + 10U < WIDTH; ++x) {
            if (x % GLYPH_SIDE < GLYPH_SIDE - 2U && mix(y * 4096U + x) % 2U == 0U) {
                put(pixels + y * page.stride + (size_t)x * CHANNELS, 20U, 30U, 40U);
            }
        }
    }
    return page;
}

typedef struct source {
    const titellus_picture *page;
    uint32_t next; /* the row that has to be asked for */
    uint32_t end; /* rows from here on cannot be read */
} source;

static bool read_source(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    source *s = context;
    CHECK(first_row == s->next && first_row + rows <= s->page->height);
    s->next += rows;
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, s->page->pixels + (first_row + y) * s->page->stride,
               s->page->width * bytes_of(s->page->layout));
    }
    return s->next <= s->end;
}

typedef struct collected {
    uint8_t *data;
    size_t size;
    size_t most; /* before it refuses more */
    const source *source;
    bool is_early; /* some came while there were rows to come */
} collected;

static bool collect(void *context, const uint8_t *data, size_t size) {
    collected *c = context;
    if (c->size + size > c->most) {
        return false;
    }
    c->is_early = c->is_early || c->source->next < c->source->page->height;
    c->data = realloc(c->data, c->size + size);
    CHECK(c->data != NULL);
    memcpy(c->data + c->size, data, size);
    c->size += size;
    return true;
}

static titellus_status write_rows(const titellus_picture *page, const titellus_options *options, uint32_t end,
                                  collected *c) {
    source s = {.page = page, .end = end};
    c->source = &s;
    const titellus_rows rows = {
        .read = read_source, .context = &s, .width = page->width, .height = page->height, .layout = page->layout};
    const titellus_sink sink = {.write = collect, .context = c};
    return titellus_write_rows(&rows, options, &sink);
}

static void compare(const titellus_picture *page, titellus_rectangle r, const uint8_t *pixels) {
    for (uint32_t y = 0; y < r.height; ++y) {
        for (uint32_t x = 0; x < r.width; ++x) {
            uint8_t rgba[CHANNELS];
            page_pixel(page, r.left + x, r.top + y, rgba);
            CHECK(memcmp(rgba, pixels + ((size_t)y * r.width + x) * CHANNELS, CHANNELS) == 0);
        }
    }
}

/* All of it, and then rectangles in any order from one reader. */
static void check_reading(const titellus_picture *page, const uint8_t *file, size_t size, uint32_t seed) {
    const titellus_rectangle all = {.width = page->width, .height = page->height};
    const titellus_options options = {.threads = 1U + seed % 3U};
    uint8_t *pixels = malloc((size_t)page->width * page->height * CHANNELS);
    CHECK(pixels != NULL);
    CHECK(titellus_read(file, size, &options, TITELLUS_RGBA, pixels, (size_t)page->width * CHANNELS) == TITELLUS_OK);
    compare(page, all, pixels);
    titellus_reader *reader = NULL;
    CHECK(titellus_reader_open(file, size, &options, &reader) == TITELLUS_OK);
    for (uint32_t i = 0; i < PARTS; ++i) {
        titellus_rectangle r = {.left = mix(seed + i * 4U) % page->width,
                                .top = mix(seed + i * 4U + 1U) % page->height};
        r.width = 1U + mix(seed + i * 4U + 2U) % (page->width - r.left);
        r.height = 1U + mix(seed + i * 4U + 3U) % (page->height - r.top);
        CHECK(titellus_reader_read(reader, r, TITELLUS_RGBA, pixels, (size_t)r.width * CHANNELS) == TITELLUS_OK);
        compare(page, r, pixels);
    }
    titellus_reader_close(reader);
    free(pixels);
}

/* Writes a page in all ways that have to give one file. */
static size_t check_page(const titellus_picture *page, size_t memory, uint32_t seed, bool *is_early) {
    titellus_options options = {.threads = 1U, .memory = memory};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(page, &options, &file, &size) == TITELLUS_OK);
    for (uint32_t threads = 1; threads <= 7U; threads += 3U) {
        collected c = {.most = SIZE_MAX};
        options.threads = threads;
        CHECK(write_rows(page, &options, page->height, &c) == TITELLUS_OK);
        CHECK(c.size == size && memcmp(c.data, file, size) == 0);
        *is_early = c.is_early;
        free(c.data);
    }
    check_reading(page, file, size, seed);
    titellus_free(file);
    return size;
}

/* A page of text that is long by itself is one frame, and hardly larger than half of it twice. */
static void check_text(void) {
    enum { ROWS = 204000 };
    titellus_picture page = draw(PAGE_TEXT, ROWS);
    bool is_early = false;
    const size_t size = check_page(&page, 0U, 1U, &is_early);
    page.height = ROWS / 2;
    uint8_t *file = NULL;
    size_t half = 0;
    CHECK(titellus_write(&page, NULL, &file, &half) == TITELLUS_OK);
    CHECK(size < half * 2U + half / 10U);
    titellus_free(file);
    free((void *)(uintptr_t)page.pixels);
}

/* A leaf can hold more letters than new ones are compared with. */
static void check_many_letters(void) {
    const titellus_picture page = draw_letters(20000U);
    const size_t memory = (size_t)1 << 28U; /* for all of it in one leaf, which a page of this size is not without it */
    bool is_early = false;
    (void)check_page(&page, memory, 5U, &is_early);
    CHECK(!is_early);
    free((void *)(uintptr_t)page.pixels);
}

/* With little memory a page becomes several frames, the first of which are there before its last rows. */
static void check_parts(uint32_t rows, uint32_t step) {
    for (uint32_t i = 0; i < PAGE_KINDS; i += step) {
        const page_kind kind = (page_kind)((PAGE_MIXED + i) % PAGE_KINDS);
        const titellus_picture page = draw(kind, rows + (uint32_t)kind);
        bool is_early = false;
        (void)check_page(&page, LITTLE_MEMORY, 10U + (uint32_t)kind, &is_early);
        CHECK(kind != PAGE_MIXED || is_early);
        free((void *)(uintptr_t)page.pixels);
    }
}

/* What the colours are is said once, before all parts. Grey is held whole, whatever the limit. */
static void check_kinds_of_pictures(uint32_t rows) {
    static const titellus_colour display_p3 = {.primaries = 12U, .transfer = 13U};
    const titellus_options options = {.threads = 3U, .memory = LITTLE_MEMORY};
    titellus_picture page = draw(PAGE_CLEAR, rows);
    page.colour = &display_p3;
    page.is_multiplied = true;
    for (uint32_t is_grey = 0; is_grey < 2U; ++is_grey) {
        uint8_t *file = NULL;
        size_t size = 0;
        titellus_info info;
        CHECK(titellus_write(&page, &options, &file, &size) == TITELLUS_OK);
        CHECK(titellus_read_info(file, size, &info) == TITELLUS_OK);
        CHECK(info.transfer == 13U && info.is_grey == (is_grey != 0U)); /* which has no primaries */
        CHECK(is_grey != 0U || (info.primaries == 12U && info.is_multiplied));
        uint8_t *pixels = malloc(page.stride * page.height);
        CHECK(pixels != NULL);
        CHECK(titellus_read(file, size, NULL, page.layout, pixels, page.stride) == TITELLUS_OK);
        CHECK(memcmp(pixels, page.pixels, page.stride * page.height) == 0);
        free(pixels);
        titellus_free(file);
        page.layout = TITELLUS_GREY; /* the same bytes, for four pixels each */
        page.width = WIDTH * CHANNELS;
        page.is_multiplied = false;
    }
    free((void *)(uintptr_t)page.pixels);
}

static void check_random_pages(uint32_t step) {
    for (uint32_t seed = 0; seed < RANDOM_PAGES; seed += step) {
        const titellus_picture page = draw_page(7000U + seed, 1100U);
        bool is_early = false;
        (void)check_page(&page, 1U + seed % 3U * LITTLE_MEMORY / 4U, seed, &is_early);
        free((void *)(uintptr_t)page.pixels);
    }
}

/* Files of several parts with some wrong bits are read or refused in good order. */
static void check_damage(uint32_t step) {
    const titellus_picture page = draw(PAGE_CLEAR, 1500U);
    const titellus_options options = {.threads = 1U, .memory = 1U};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, &options, &file, &size) == TITELLUS_OK);
    uint8_t *damaged = malloc(size);
    uint8_t *pixels = malloc(page.stride * page.height);
    CHECK(damaged != NULL && pixels != NULL);
    uint32_t refused = 0;
    for (uint32_t seed = 0; seed < DAMAGED_FILES; seed += step) {
        memcpy(damaged, file, size);
        for (uint32_t i = 0; i <= seed % 3U; ++i) {
            damaged[mix(seed * 8U + i) % size] ^= (uint8_t)(1U << mix(seed * 8U + i + 4U) % 8U);
        }
        const titellus_rectangle part = {.top = seed * 37U % 1000U, .width = WIDTH, .height = 1U + seed % 500U};
        titellus_reader *reader = NULL;
        titellus_status status = titellus_reader_open(damaged, size - seed % 2U * (seed % 97U), NULL, &reader);
        if (status == TITELLUS_OK) {
            status = titellus_reader_read(reader, part, TITELLUS_RGBA, pixels, page.stride);
            titellus_reader_close(reader);
        }
        refused += (status != TITELLUS_OK) ? 1U : 0U;
    }
    CHECK(refused > DAMAGED_FILES / step / 10U && refused < DAMAGED_FILES / step);
    free(pixels);
    free(damaged);
    titellus_free(file);
    free((void *)(uintptr_t)page.pixels);
}

typedef struct stopper {
    _Atomic uint32_t left; /* times that it still says to go on */
    _Atomic bool has_stopped;
} stopper;

static bool ask(void *context) {
    stopper *s = context;
    uint32_t left = atomic_load(&s->left);
    while (left > 0U && !atomic_compare_exchange_weak(&s->left, &left, left - 1U)) {
    }
    if (left == 0U) {
        atomic_store(&s->has_stopped, true);
    }
    return left == 0U;
}

static void check_stops(uint32_t step) {
    const titellus_picture page = draw(PAGE_CLEAR, 3000U);
    for (uint32_t threads = 1; threads <= 4U; threads += 3U) {
        bool is_done = false;
        for (uint32_t left = 0; !is_done; left += step + left / 4U) {
            stopper s = {.left = left};
            collected c = {.most = SIZE_MAX};
            const titellus_options options = {
                .threads = threads, .memory = LITTLE_MEMORY, .cancelled = ask, .cancel_context = &s};
            const titellus_status status = write_rows(&page, &options, page.height, &c);
            is_done = status == TITELLUS_OK;
            CHECK(is_done || (status == TITELLUS_CANCELLED && atomic_load(&s.has_stopped)));
            free(c.data);
        }
    }
    const titellus_options options = {.threads = 3U, .memory = LITTLE_MEMORY};
    for (uint32_t end = 0; end < page.height; end += 500U) {
        collected c = {.most = SIZE_MAX};
        CHECK(write_rows(&page, &options, end, &c) == TITELLUS_SOURCE_FAILED);
        free(c.data);
        c = (collected){.most = end * 8U};
        CHECK(write_rows(&page, &options, page.height, &c) == TITELLUS_SINK_FAILED);
        free(c.data);
    }
    free((void *)(uintptr_t)page.pixels);
}

/* Any step but 1 leaves out the two pages that take the longest, and makes others shorter. */
int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_parts((step == 1U) ? 9000U : 5000U, step);
    check_kinds_of_pictures((step == 1U) ? 5000U : 2500U);
    check_random_pages(step);
    check_damage(step);
    check_stops(step);
    if (step == 1U) {
        check_many_letters();
        check_text();
    }
    return 0;
}
