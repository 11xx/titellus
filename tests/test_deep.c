#include <stdatomic.h>
#include <string.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"

/* Pictures of more than 8 bits, and grey ones, are written, read back and compared. */
enum {
    PAGES = 260,
    MOST_SIDE = 330,
    LARGE_PAGES = 5,
    LARGE_SIDE = 1500,
    PHOTOGRAPHS = 3,
    SMALL_PHOTOGRAPHS = 28, /* of a few groups */
    SMALL_SIDE = 640,
    STOPPED_PHOTOGRAPHS = 3,
    STOPPED_PAGES = 7,
    STOPPED_SIDE = 500,
    ROW_PAGES = 28, /* the last ones are photographs */
};

static const titellus_layout layouts[] = {
    TITELLUS_GREY,   TITELLUS_GREY_ALPHA, TITELLUS_RGB16,        TITELLUS_RGBA16,
    TITELLUS_BGRA16, TITELLUS_GREY16,     TITELLUS_GREY_ALPHA16,
};

enum {
    LAYOUTS = sizeof layouts / sizeof *layouts,
};

/* Compares all pixels that a file gives in a layout. */
static void check_layout(const titellus_picture *picture, const uint8_t *file, size_t size, titellus_layout layout,
                         uint32_t bits, uint32_t threads) {
    const uint32_t most = (1U << bits) - 1U;
    const size_t stride = (size_t)picture->width * deep_samples(layout) * (deep_is_wide(layout) ? 2U : 1U);
    uint8_t *pixels = malloc(stride * picture->height);
    CHECK(pixels != NULL);
    const titellus_options options = {.threads = threads};
    CHECK(titellus_read(file, size, &options, layout, pixels, stride) == TITELLUS_OK);
    for (uint32_t y = 0; y < picture->height; ++y) {
        for (uint32_t x = 0; x < picture->width; ++x) {
            uint32_t want[4];
            uint32_t got[4];
            deep_pixel(picture->pixels, picture->stride, picture->layout, most, x, y, want);
            deep_pixel(pixels, stride, layout, most, x, y, got);
            want[3] = deep_has_alpha(layout) ? want[3] : most;
            CHECK(memcmp(want, got, sizeof want) == 0);
        }
    }
    free(pixels);
}

/* Writes a picture with one thread and with several, which has to give the same file, and reads it. */
static size_t check_picture(const titellus_picture *picture, uint32_t bits, uint32_t threads) {
    uint8_t *files[2];
    size_t sizes[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        const titellus_options options = {.threads = (i == 0U) ? 1U : threads};
        CHECK(titellus_write(picture, &options, &files[i], &sizes[i]) == TITELLUS_OK);
    }
    CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
    titellus_info info;
    CHECK(titellus_read_info(files[0], sizes[0], &info) == TITELLUS_OK);
    CHECK(info.can_read && !info.has_other_colours && info.primaries == 1U && info.transfer == 13U);
    CHECK(info.width == picture->width && info.height == picture->height && info.bits == bits);
    CHECK(info.is_grey == deep_is_grey(picture->layout) && !info.is_multiplied && !info.has_profile);
    check_layout(picture, files[0], sizes[0], info.is_grey ? TITELLUS_GREY_ALPHA16 : TITELLUS_RGBA16, bits, threads);
    check_layout(picture, files[0], sizes[0], (threads % 2U == 0U) ? TITELLUS_BGRA16 : TITELLUS_RGB16, bits, 1U);
    if (bits == 8U) {
        check_layout(picture, files[0], sizes[0], TITELLUS_BGRA, bits, threads);
        check_layout(picture, files[0], sizes[0], info.is_grey ? TITELLUS_GREY : TITELLUS_RGB, bits, 1U);
    }
    titellus_free(files[0]);
    titellus_free(files[1]);
    return sizes[0];
}

static void check_pages(uint32_t first, uint32_t count, uint32_t most_side, uint32_t step) {
    for (uint32_t seed = first; seed < first + count; seed += step) {
        const titellus_picture page = draw_page(seed, most_side);
        const titellus_layout layout = layouts[seed % LAYOUTS];
        const uint32_t bits = deep_is_wide(layout) ? 8U + seed / LAYOUTS % 9U : 8U;
        const titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)(seed / 3U % DEEP_CURVES));
        check_picture(&deep, bits, 2U + seed % 7U);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
}

static void check_photographs(uint32_t step) {
    static const uint32_t depths[PHOTOGRAPHS] = {10U, 16U, 8U};
    static const titellus_layout kinds[PHOTOGRAPHS] = {TITELLUS_RGB16, TITELLUS_BGRA16, TITELLUS_GREY};
    for (uint32_t i = 0; i < PHOTOGRAPHS; i += step) {
        const titellus_picture page = draw_photograph(i + 1U, LARGE_SIDE);
        const titellus_picture deep = deepen_page(&page, kinds[i], depths[i], (i < 2U) ? DEEP_NOISY : DEEP_EVEN);
        check_picture(&deep, depths[i], 3U + i);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
}

/* Photographs of a few groups, some of which are narrow or low. */
static void check_small_photographs(uint32_t step) {
    for (uint32_t i = 0; i < SMALL_PHOTOGRAPHS; i += step) {
        const titellus_picture page = draw_photograph(i, SMALL_SIDE);
        const titellus_layout layout = layouts[i % LAYOUTS];
        const uint32_t bits = deep_is_wide(layout) ? 16U - i / LAYOUTS * 2U - i % 2U : 8U;
        titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)((i + i / LAYOUTS) % DEEP_CURVES));
        const uint32_t narrow = 512U + 1U + i / 3U;
        deep.width = (i % 3U == 0U && narrow < deep.width) ? narrow : deep.width;
        check_picture(&deep, bits, 2U + i % 5U);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
}

typedef struct stopper {
    _Atomic uint32_t left; /* times that it still says to go on */
} stopper;

static bool ask_stopper(void *context) {
    stopper *s = context;
    uint32_t left = atomic_load(&s->left);
    while (left > 0U && !atomic_compare_exchange_weak(&s->left, &left, left - 1U)) {
    }
    return left == 0U;
}

/* Writing ends in good order wherever it is stopped. */
static void check_stops(uint32_t seed, bool is_photograph) {
    const titellus_picture page = is_photograph ? draw_photograph(seed, SMALL_SIDE) : draw_page(seed, STOPPED_SIDE);
    const titellus_layout layout = layouts[seed % LAYOUTS];
    const uint32_t bits = deep_is_wide(layout) ? 9U + seed : 8U;
    const titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)(seed % DEEP_CURVES));
    titellus_status status = TITELLUS_CANCELLED;
    for (uint32_t steps = 0; status != TITELLUS_OK; steps += 1U + steps / 16U) {
        stopper s = {.left = steps};
        const titellus_options options = {
            .threads = 1U + seed % 4U,
            .cancelled = ask_stopper,
            .cancel_context = &s,
        };
        uint8_t *file = NULL;
        size_t size = 0;
        status = titellus_write(&deep, &options, &file, &size);
        CHECK(status == TITELLUS_OK || (status == TITELLUS_CANCELLED && file == NULL));
        titellus_free(file);
    }
    free((void *)(uintptr_t)deep.pixels);
    free((void *)(uintptr_t)page.pixels);
}

static bool give_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    const titellus_picture *p = context;
    const size_t row = (size_t)p->width * deep_samples(p->layout) * (deep_is_wide(p->layout) ? 2U : 1U);
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, p->pixels + (first_row + y) * p->stride, row);
    }
    return true;
}

typedef struct expected {
    const uint8_t *file;
    size_t size;
    size_t at;
} expected;

static bool compare_piece(void *context, const uint8_t *data, size_t size) {
    expected *e = context;
    CHECK(size <= e->size - e->at && memcmp(e->file + e->at, data, size) == 0);
    e->at += size;
    return true;
}

/* Rows give the same file as a picture, and a rectangle the same pixels as the whole. */
static void check_parts(uint32_t seed, bool is_photograph) {
    const titellus_picture page = is_photograph ? draw_photograph(seed, SMALL_SIDE) : draw_page(seed, MOST_SIDE);
    const titellus_layout layout = layouts[seed % LAYOUTS];
    const uint32_t bits = deep_is_wide(layout) ? 10U + seed % 7U : 8U;
    const titellus_colour colour = {.primaries = 9U, .transfer = 16U};
    titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)(seed % DEEP_CURVES));
    deep.colour = &colour;
    deep.is_multiplied = deep_has_alpha(layout);
    expected e = {0};
    uint8_t *file = NULL;
    CHECK(titellus_write(&deep, NULL, &file, &e.size) == TITELLUS_OK);
    e.file = file;
    const titellus_rows rows = {
        .read = give_rows,
        .context = &deep,
        .width = deep.width,
        .height = deep.height,
        .layout = layout,
        .bits = deep.bits,
        .is_multiplied = deep.is_multiplied,
        .colour = &colour,
    };
    const titellus_sink sink = {.write = compare_piece, .context = &e};
    CHECK(titellus_write_rows(&rows, NULL, &sink) == TITELLUS_OK && e.at == e.size);

    const uint32_t most = (1U << bits) - 1U;
    const titellus_rectangle part = {.left = page.width / 3U,
                                     .top = page.height / 4U,
                                     .width = page.width - page.width / 2U,
                                     .height = page.height - page.height / 2U};
    const size_t stride = (size_t)part.width * 8U;
    uint8_t *pixels = malloc(stride * part.height);
    CHECK(pixels != NULL);
    titellus_reader *reader = NULL;
    CHECK(titellus_reader_open(file, e.size, NULL, &reader) == TITELLUS_OK);
    CHECK(titellus_reader_read(reader, part, TITELLUS_RGBA16, pixels, stride) == TITELLUS_OK);
    for (uint32_t i = 0; i < part.width * part.height; ++i) {
        uint32_t want[4];
        uint32_t got[4];
        const uint32_t x = i % part.width;
        const uint32_t y = i / part.width;
        deep_pixel(deep.pixels, deep.stride, layout, most, part.left + x, part.top + y, want);
        deep_pixel(pixels, stride, TITELLUS_RGBA16, most, x, y, got);
        CHECK(memcmp(want, got, sizeof want) == 0);
    }
    titellus_reader_close(reader);
    free(pixels);
    titellus_free(file);
    free((void *)(uintptr_t)deep.pixels);
    free((void *)(uintptr_t)page.pixels);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_pages(0U, PAGES, MOST_SIDE, step);
    check_pages(PAGES, LARGE_PAGES, LARGE_SIDE, step);
    check_photographs(step);
    check_small_photographs(step);
    for (uint32_t seed = 0; seed < STOPPED_PAGES; seed += step) {
        check_stops(seed, false);
    }
    for (uint32_t seed = 0; seed < STOPPED_PHOTOGRAPHS; seed += step) {
        check_stops(seed, true);
    }
    for (uint32_t seed = 0; seed < ROW_PAGES; seed += step) {
        check_parts(seed, seed >= ROW_PAGES - LAYOUTS);
    }
    return 0;
}
