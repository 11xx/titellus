#include "folds.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"
#include "memory.h"
#include "recut.h"
#include "titellus.h"

/* Regions with much that is even are cut into strips, icons too, and tall pieces into parts. */

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    return v ^ v >> 16U;
}

/* What there is in a picture besides its ground. */
typedef enum subject {
    DIAGRAM, /* spots of few colours in some cells of a table whose cells are even, on a page */
    ICON, /* spots of ever new colours on a clear ground that hides colours */
    SPRITES, /* the same spot over and over */
} subject;

enum { CELL = 96 };

static uint32_t subject_pixel(subject kind, uint32_t x, uint32_t y) {
    const uint32_t cell = y / CELL * 64U + x / CELL;
    const uint32_t dx = x % CELL;
    const uint32_t dy = y % CELL;
    const uint32_t far = (dx - 40U) * (dx - 40U) + (dy - 45U) * (dy - 45U);
    const bool is_spot = far < 900U && (kind != ICON || mix(cell) % 3U != 0U);
    switch (kind) {
    case DIAGRAM:
        return 0xFF000000U | (is_spot ? 0x010203U * (mix(x * 4096U + y) % 40U) : mix(1U + cell % 5U));
    case ICON:
        return is_spot ? (x * 5U + y * 3U) / 7U % 256U * 0x000101U + (mix(x + y * 4096U) % 8U << 16U) +
                             (((far < 800U) ? 255U : 900U - far) << 24U)
                       : (x / CELL % 2U) * 0x123456U;
    default:
        return is_spot ? 0xFF000000U | (mix(dx * 256U + dy) & 0x3F3F3FU) : 0U;
    }
}

static uint8_t *draw(subject kind, uint32_t width, uint32_t height, titellus_layout layout) {
    const uint32_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
    const bool is_swapped = layout == TITELLUS_BGR || layout == TITELLUS_BGRA;
    uint8_t *pixels = malloc((size_t)width * height * bytes);
    CHECK(pixels != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t pixel = subject_pixel(kind, x, y);
            uint8_t *to = pixels + ((size_t)y * width + x) * bytes;
            for (uint32_t c = 0; c < bytes; ++c) {
                to[c] = (uint8_t)(pixel >> (8U * ((is_swapped && c < 3U) ? 2U - c : c)));
            }
        }
    }
    return pixels;
}

/* Writes and reads a picture, and returns how many frames its file has. */
static uint32_t check_file(subject kind, uint32_t width, uint32_t height, titellus_layout layout) {
    const uint32_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
    const size_t stride = (size_t)width * bytes;
    uint8_t *pixels = draw(kind, width, height, layout);
    uint8_t *back = malloc(stride * height);
    CHECK(back != NULL);
    const titellus_picture picture = {
        .pixels = pixels, .stride = stride, .width = width, .height = height, .layout = layout};
    uint8_t *files[2] = {NULL};
    size_t sizes[2] = {0};
    for (uint32_t i = 0; i < 2U; ++i) {
        const titellus_options options = {.threads = 1U + 6U * i};
        CHECK(titellus_write(&picture, &options, &files[i], &sizes[i]) == TITELLUS_OK);
        memset(back, 0x5A, stride * height);
        CHECK(titellus_read(files[i], sizes[i], &options, layout, back, stride) == TITELLUS_OK);
        CHECK(memcmp(pixels, back, stride * height) == 0);
    }
    CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
    uint32_t frames = 0;
    if (memcmp(files[0], "\xFF\x0A", 2U) == 0) { /* without a container */
        frames = count_frames(files[0], sizes[0]);
    }
    titellus_free(files[0]);
    titellus_free(files[1]);
    free(pixels);
    free(back);
    return frames;
}

/* The same subjects with other samples than colours of 8 bits, on the same ways. */
static void check_deep(subject kind, titellus_layout layout, uint32_t bits, deep_curve curve) {
    enum { WIDTH = 700, HEIGHT = 420 };
    uint8_t *pixels = draw(kind, WIDTH, HEIGHT, TITELLUS_RGBA);
    const titellus_picture page = {
        .pixels = pixels, .stride = WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGBA};
    const titellus_picture deep = deepen_page(&page, layout, bits, curve);
    const size_t row = (size_t)WIDTH * deep_samples(layout) * (deep_is_wide(layout) ? 2U : 1U);
    uint8_t *back = malloc(row * HEIGHT);
    uint8_t *file = NULL;
    size_t size = 0;
    const titellus_options options = {.threads = 3};
    CHECK(back != NULL && titellus_write(&deep, &options, &file, &size) == TITELLUS_OK);
    CHECK(titellus_read(file, size, &options, layout, back, row) == TITELLUS_OK);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        CHECK(memcmp((const uint8_t *)deep.pixels + y * deep.stride, back + y * row, row) == 0);
    }
    titellus_free(file);
    free((void *)(uintptr_t)deep.pixels);
    free(back);
    free(pixels);
}

/* All that strips leave out is even in blocks, belongs to the ground, and they do not overlap. */
static void check_strips(subject kind, uint32_t width, uint32_t height, tit_region box, bool must_fold) {
    uint8_t *pixels = draw(kind, width, height, TITELLUS_RGBA);
    const tit_view view = {
        .pixels = pixels, .stride = (size_t)width * 4U, .width = width, .height = height, .bytes = 4U};
    tit_maps maps = {.words = tit_row_words(width), .height = height};
    const size_t words = maps.words * height;
    maps.like_left = calloc(words, sizeof(uint64_t));
    maps.like_up = calloc(words, sizeof(uint64_t));
    maps.ground = calloc(words, sizeof(uint64_t));
    uint8_t *covered = calloc((size_t)width * height, 1U);
    CHECK(maps.like_left != NULL && maps.like_up != NULL && maps.ground != NULL && covered != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        tit_scan_row_plain(&view, y, maps.like_left + y * maps.words, maps.like_up + y * maps.words);
    }
    tit_regions regions = {0};
    CHECK(tit_add_region(&regions, &maps, box) && tit_fold_regions(&regions, &maps));
    CHECK(must_fold == (regions.count > 1U));
    for (uint32_t i = 0; i < regions.count; ++i) {
        const tit_region *r = &regions.items[i];
        CHECK(r->x >= box.x && r->y >= box.y && r->x + r->width <= box.x + box.width &&
              r->y + r->height <= box.y + box.height);
        for (uint32_t y = r->y; y < r->y + r->height; ++y) {
            for (uint32_t x = r->x; x < r->x + r->width; ++x) {
                CHECK(covered[(size_t)y * width + x]++ == 0U);
            }
        }
    }
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const bool is_inside = x - box.x < box.width && y - box.y < box.height;
            const bool is_ground = (maps.ground[y * maps.words + x / 64U] >> (x % 64U) & 1U) != 0U;
            const bool is_free = is_inside && covered[(size_t)y * width + x] == 0U;
            CHECK(is_ground == is_free);
            const uint32_t left = x - (x - box.x) % 4U;
            const uint32_t top = y - (y - box.y) % 32U;
            CHECK(!is_free || tit_view_pixel(&view, x, y) == tit_view_pixel(&view, left, top));
        }
    }
    tit_drop(regions.items);
    free(maps.like_left);
    free(maps.like_up);
    free(maps.ground);
    free(covered);
    free(pixels);
}

/* A number for each pixel of a piece, however it is cut: where it lies in its word. */
static uint32_t source_of(const tit_piece *p, uint32_t x, uint32_t y) {
    return p->word << 24U | (p->y + y) << 12U | (p->x + x);
}

/* Puts all places onto a page. Each pixel is put there once at most. */
static void place_all(const tit_matches *m, uint32_t *page, uint32_t side) {
    for (uint32_t i = 0; i < m->place_count; ++i) {
        const tit_place *place = &m->places[i];
        const tit_cut *cut = &m->cuts[place->cut];
        const tit_piece *piece = &m->pieces[cut->piece];
        CHECK(cut->x + cut->width <= piece->width && cut->y + cut->height <= piece->height);
        for (uint32_t y = 0; y < cut->height; ++y) {
            for (uint32_t x = 0; x < cut->width; ++x) {
                uint32_t *to = &page[(size_t)(place->y + y) * side + place->x + x];
                CHECK(*to == 0U);
                *to = source_of(piece, cut->x + x, cut->y + y);
            }
        }
    }
}

static void check_recut(uint32_t rows) {
    enum { SIDE = 512, PIECES = 6, CUTS = 40, STEP = 80 };
    tit_matches m = {
        .pieces = tit_new(PIECES * sizeof *m.pieces),
        .cuts = tit_new(CUTS * sizeof *m.cuts),
        .places = tit_new(CUTS * sizeof *m.places),
        .piece_count = PIECES,
        .cut_count = CUTS,
        .place_count = CUTS,
    };
    uint32_t *before = calloc((size_t)SIDE * SIDE, sizeof *before);
    uint32_t *after = calloc((size_t)SIDE * SIDE, sizeof *after);
    CHECK(m.pieces != NULL && m.cuts != NULL && m.places != NULL && before != NULL && after != NULL);
    for (uint32_t i = 0; i < PIECES; ++i) {
        m.pieces[i] = (tit_piece){.word = i + 1U,
                                  .x = i,
                                  .y = 2U * i,
                                  .width = 5U + i,
                                  .height = (i == 0U) ? 1U : 16U * i - i % 2U,
                                  .sheet = (i % 3U == 2U) ? TIT_LETTERS : TIT_PHOTOS};
    }
    for (uint32_t i = 0; i < CUTS; ++i) {
        const tit_piece *p = &m.pieces[i % PIECES];
        const uint32_t y = mix(i) % p->height;
        const uint32_t x = mix(i + CUTS) % p->width;
        m.cuts[i] = (tit_cut){.piece = i % PIECES,
                              .x = x,
                              .y = y,
                              .width = p->width - x,
                              .height = 1U + mix(i + 2U * CUTS) % (p->height - y),
                              .uses = 1U};
        m.places[i] = (tit_place){.cut = i, .x = i % 25U * 20U, .y = i / 25U * STEP};
    }
    place_all(&m, before, SIDE);
    const uint64_t more = tit_recut_places(&m, TIT_PHOTOS, rows);
    tit_matches parts;
    CHECK(tit_recut(&parts, &m, TIT_PHOTOS, rows));
    CHECK(parts.place_count == CUTS + more);
    for (uint32_t i = 0; i < parts.piece_count; ++i) {
        CHECK(parts.pieces[i].sheet == TIT_LETTERS || parts.pieces[i].height <= rows);
    }
    place_all(&parts, after, SIDE);
    CHECK(memcmp(before, after, (size_t)SIDE * SIDE * sizeof *before) == 0);
    tit_free_matches(&parts);
    tit_free_matches(&m);
    free(before);
    free(after);
}

static void check_icon(subject kind, bool must_be_one) {
    enum { SIDE = 600 };
    uint8_t *pixels = draw(kind, SIDE, SIDE, TITELLUS_RGBA);
    const tit_view view = {.pixels = pixels, .stride = SIDE * 4U, .width = SIDE, .height = SIDE, .bytes = 4U};
    for (uint32_t threads = 1; threads <= 3U; ++threads) {
        tit_pool *pool = tit_pool_open(threads, threads, NULL);
        bool is_icon = !must_be_one;
        CHECK(pool != NULL && tit_is_icon(pool, &view, &is_icon) && is_icon == must_be_one);
        tit_pool_close(pool);
    }
    free(pixels);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_strips(DIAGRAM, 700U, 500U, (tit_region){.width = 700U, .height = 500U}, true);
    check_strips(DIAGRAM, 1500U, 333U, (tit_region){.x = 67U, .y = 96U, .width = 1301U, .height = 230U}, true);
    check_strips(DIAGRAM, 300U, 200U, (tit_region){.x = 25U, .y = 30U, .width = 30U, .height = 30U}, false);
    check_strips(ICON, 641U, 257U, (tit_region){.width = 641U, .height = 257U}, true);
    for (uint32_t rows = 1; rows <= 128U; rows *= 2U) {
        check_recut(rows);
    }
    check_recut(37U);
    check_icon(ICON, true);
    check_icon(SPRITES, false);
    check_icon(DIAGRAM, false);
    static const titellus_layout layouts[] = {TITELLUS_RGB, TITELLUS_BGR, TITELLUS_RGBA, TITELLUS_BGRA};
    for (uint32_t i = 0; i < sizeof layouts / sizeof *layouts; i += step) {
        (void)check_file(DIAGRAM, 1100U, 700U, layouts[i]);
        (void)check_file(DIAGRAM, 97U, 1500U, layouts[i]);
    }
    CHECK(check_file(ICON, 700U, 700U, TITELLUS_RGBA) == 2U); /* a sheet, and what it is put on */
    CHECK(check_file(ICON, 1403U, 301U, TITELLUS_BGRA) == 2U);
    (void)check_file(ICON, 66000U, 1U, TITELLUS_RGBA);
    (void)check_file(ICON, 1U, 66000U, TITELLUS_RGBA);
    (void)check_file(ICON, 2200U, 33U, TITELLUS_RGBA);
    (void)check_file(SPRITES, 700U, 700U, TITELLUS_RGBA);
    for (uint32_t curve = 0; curve < DEEP_CURVES; curve += step) {
        check_deep(DIAGRAM, TITELLUS_RGB16, 16U, (deep_curve)curve);
        check_deep(DIAGRAM, TITELLUS_GREY16, 12U, (deep_curve)curve);
        check_deep(ICON, TITELLUS_BGRA16, 10U, (deep_curve)curve);
        check_deep(ICON, TITELLUS_GREY_ALPHA16, 16U, (deep_curve)curve);
    }
    check_deep(DIAGRAM, TITELLUS_GREY, 8U, DEEP_EVEN);
    check_deep(ICON, TITELLUS_GREY_ALPHA, 8U, DEEP_EVEN);
    return 0;
}
