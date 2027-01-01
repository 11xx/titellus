#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "titellus.h"

#include "check.h"
#include "tiny_files.h"

enum {
    WIDTH = 21,
    HEIGHT = 14,
};

typedef struct sample_file {
    const uint8_t *data;
    size_t size;
    bool has_alpha;
} sample_file;

static const sample_file files[] = {
    {fast_file, sizeof fast_file, false},    {weighted_file, sizeof weighted_file, false},
    {learnt_file, sizeof learnt_file, true}, {squeezed_file, sizeof squeezed_file, false},
    {boxed_file, sizeof boxed_file, true},
};

/* The picture that all files show. */
static void draw(uint32_t x, uint32_t y, bool has_alpha, uint8_t *rgba) {
    rgba[0] = (uint8_t)(x * 12U + y);
    rgba[1] = (uint8_t)(x * y);
    rgba[2] = (uint8_t)(((x / 5U & 1U) != 0U) ? 255U - 9U * y : 40U);
    rgba[3] = (uint8_t)(has_alpha ? 255U - x * y : 255U);
}

static void check_pixels(const uint8_t *pixels, titellus_rectangle r, titellus_layout layout, bool has_alpha) {
    const size_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
    const bool is_bgr = layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
    const bool shows_alpha = has_alpha && (layout == TITELLUS_RGBA || layout == TITELLUS_BGRA);
    for (uint32_t y = 0; y < r.height; ++y) {
        for (uint32_t x = 0; x < r.width; ++x) {
            uint8_t want[4];
            draw(r.left + x, r.top + y, shows_alpha, want);
            const uint8_t *got = pixels + ((size_t)y * r.width + x) * bytes;
            CHECK(got[is_bgr ? 2 : 0] == want[0] && got[1] == want[1] && got[is_bgr ? 0 : 2] == want[2]);
            CHECK(bytes == 3U || got[3] == want[3]);
        }
    }
}

static void check_file(const sample_file *file) {
    static uint8_t pixels[WIDTH * HEIGHT * 4];
    titellus_info info;
    CHECK(titellus_read_info(file->data, file->size, &info) == TITELLUS_OK);
    CHECK(info.width == WIDTH && info.height == HEIGHT && info.has_alpha == file->has_alpha && info.can_read);
    const titellus_rectangle all = {.width = WIDTH, .height = HEIGHT};
    for (int layout = TITELLUS_RGB; layout <= (int)TITELLUS_BGR; ++layout) {
        const size_t stride = WIDTH * ((layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U);
        CHECK(titellus_read(file->data, file->size, NULL, (titellus_layout)layout, pixels, stride) == TITELLUS_OK);
        check_pixels(pixels, all, (titellus_layout)layout, file->has_alpha);
    }
    CHECK(titellus_read(file->data, file->size, NULL, TITELLUS_RGB, pixels, WIDTH * 3U - 1U) == TITELLUS_BAD_ARGUMENT);
    titellus_reader *reader;
    CHECK(titellus_reader_open(file->data, file->size, NULL, &reader) == TITELLUS_OK);
    for (uint32_t i = 0; i < 40U; ++i) {
        titellus_rectangle r = {.left = i * 7U % WIDTH, .top = i * 5U % HEIGHT};
        r.width = 1U + i * 3U % (WIDTH - r.left);
        r.height = 1U + i * 11U % (HEIGHT - r.top);
        CHECK(titellus_reader_read(reader, r, TITELLUS_RGBA, pixels, (size_t)r.width * 4U) == TITELLUS_OK);
        check_pixels(pixels, r, TITELLUS_RGBA, file->has_alpha);
    }
    const titellus_rectangle outside = {.left = 1U, .width = WIDTH, .height = 1U};
    CHECK(titellus_reader_read(reader, outside, TITELLUS_RGBA, pixels, sizeof pixels) == TITELLUS_BAD_ARGUMENT);
    titellus_reader_close(reader);
}

/* No part of a file is enough to read it, and none is taken for a file of another kind. */
static void check_cuts(const sample_file *file) {
    static uint8_t pixels[WIDTH * HEIGHT * 4];
    for (size_t size = 0; size < file->size; ++size) {
        uint8_t *part = malloc(size + 1U);
        CHECK(part != NULL);
        memcpy(part, file->data, size);
        CHECK(titellus_read(part, size, NULL, TITELLUS_RGBA, pixels, WIDTH * 4U) == TITELLUS_CUT_OFF);
        free(part);
    }
}

static bool cancel(void *context) {
    int *left = context;
    *left -= 1;
    return *left < 0;
}

static void check_limits(const sample_file *file) {
    static uint8_t pixels[WIDTH * HEIGHT * 4];
    titellus_options options = {.threads = 1U, .memory = 1000U};
    CHECK(titellus_read(file->data, file->size, &options, TITELLUS_RGBA, pixels, WIDTH * 4U) == TITELLUS_TOO_LARGE);
    int left = 3;
    options = (titellus_options){.threads = 1U, .cancelled = cancel, .cancel_context = &left};
    CHECK(titellus_read(file->data, file->size, &options, TITELLUS_RGBA, pixels, WIDTH * 4U) == TITELLUS_CANCELLED);
}

static void check_new(const sample_file *file) {
    uint8_t *pixels = NULL;
    titellus_info info;
    const titellus_rectangle all = {.width = WIDTH, .height = HEIGHT};
    CHECK(titellus_read_new(file->data, file->size, NULL, TITELLUS_BGRA, &pixels, &info) == TITELLUS_OK);
    CHECK(info.width == WIDTH && info.height == HEIGHT);
    check_pixels(pixels, all, TITELLUS_BGRA, file->has_alpha);
    titellus_free(pixels);
    CHECK(titellus_read_new(file->data, file->size, NULL, TITELLUS_RGB, &pixels, NULL) == TITELLUS_OK);
    check_pixels(pixels, all, TITELLUS_RGB, file->has_alpha);
    titellus_free(pixels);
    pixels = NULL;
    CHECK(titellus_read_new(file->data, file->size - 1U, NULL, TITELLUS_RGB, &pixels, NULL) != TITELLUS_OK);
    CHECK(pixels == NULL);
}

/* Large enough for several threads and for memory by the page. */
enum { LARGE = 1200 };

static uint8_t large_byte(size_t i) {
    const uint32_t x = (uint32_t)(i / 3U % LARGE);
    const uint32_t y = (uint32_t)(i / 3U / LARGE);
    return (uint8_t)((x * y >> 6U) + (x * 7919U + y * 104729U) % 5U + i % 3U * 9U);
}

static void check_large(const uint8_t *pixels) {
    for (size_t i = 0; i < (size_t)LARGE * LARGE * 3U; ++i) {
        CHECK(pixels[i] == large_byte(i));
    }
}

static void *close_reader(void *reader) {
    titellus_reader_close(reader);
    return NULL;
}

/* What is left in a thread by a reader that another thread closed must not harm the next one. */
static void check_threads(const uint8_t *file, size_t size) {
    enum { STRIDE = LARGE * 3 };
    const titellus_rectangle all = {.width = LARGE, .height = LARGE};
    uint8_t *pixels = malloc((size_t)STRIDE * LARGE);
    CHECK(pixels != NULL);
    for (uint32_t threads = 1; threads <= 4U; threads *= 4U) {
        const titellus_options options = {.threads = threads};
        titellus_reader *reader;
        CHECK(titellus_reader_open(file, size, &options, &reader) == TITELLUS_OK);
        CHECK(titellus_reader_read(reader, all, TITELLUS_RGB, pixels, STRIDE) == TITELLUS_OK);
        check_large(pixels);
        pthread_t other;
        CHECK(pthread_create(&other, NULL, close_reader, reader) == 0);
        CHECK(pthread_join(other, NULL) == 0);
        uint8_t *again;
        CHECK(titellus_read_new(file, size, &(titellus_options){.threads = 1U}, TITELLUS_RGB, &again, NULL) ==
              TITELLUS_OK);
        check_large(again);
        titellus_free(again);
    }
    free(pixels);
}

/* A picture whose rows come from a file of titellus, which is read whole for each of them that is asked for. */
typedef struct nested {
    const uint8_t *file;
    size_t size;
    uint8_t *copy;
    size_t copy_size;
} nested;

static bool read_nested(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    const nested *n = context;
    uint8_t *all;
    if (titellus_read_new(n->file, n->size, NULL, TITELLUS_RGB, &all, NULL) != TITELLUS_OK) {
        return false;
    }
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, all + (size_t)(first_row + y) * LARGE * 3U, (size_t)LARGE * 3U);
    }
    titellus_free(all);
    return true;
}

static bool keep_file(void *context, const uint8_t *data, size_t size) {
    nested *n = context;
    uint8_t *more = realloc(n->copy, n->copy_size + size);
    CHECK(more != NULL);
    memcpy(more + n->copy_size, data, size);
    n->copy = more;
    n->copy_size += size;
    return true;
}

static void check_large_file(void) {
    uint8_t *pixels = malloc((size_t)LARGE * LARGE * 3U);
    CHECK(pixels != NULL);
    for (size_t i = 0; i < (size_t)LARGE * LARGE * 3U; ++i) {
        pixels[i] = large_byte(i);
    }
    const titellus_picture picture = {
        .pixels = pixels, .stride = (size_t)LARGE * 3U, .width = LARGE, .height = LARGE, .layout = TITELLUS_RGB};
    nested n = {0};
    uint8_t *file;
    CHECK(titellus_write(&picture, NULL, &file, &n.size) == TITELLUS_OK);
    n.file = file;
    check_threads(file, n.size);
    const titellus_rows rows = {
        .read = read_nested, .context = &n, .width = LARGE, .height = LARGE, .layout = TITELLUS_RGB};
    const titellus_sink sink = {.write = keep_file, .context = &n};
    CHECK(titellus_write_rows(&rows, NULL, &sink) == TITELLUS_OK);
    CHECK(n.copy_size == n.size && memcmp(n.copy, file, n.size) == 0);
    free(n.copy);
    titellus_free(file);
    free(pixels);
}

/* Rows are held wider than one pixel is, which the usual limit has to allow for. */
static void check_narrow(void) {
    enum { LENGTH = 1000000 };
    uint8_t *pixels = malloc(2U * LENGTH);
    uint8_t *back = malloc(2U * LENGTH);
    CHECK(pixels != NULL && back != NULL);
    uint32_t random = 1;
    for (size_t i = 0; i < 2U * LENGTH; ++i) {
        random = random * 1664525U + 1013904223U;
        pixels[i] = (uint8_t)(random >> 24U);
    }
    const titellus_picture picture = {
        .pixels = pixels, .stride = 2U, .width = 1U, .height = LENGTH, .layout = TITELLUS_GREY_ALPHA};
    uint8_t *file;
    size_t size;
    CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
    CHECK(titellus_read(file, size, NULL, TITELLUS_GREY_ALPHA, back, 2U) == TITELLUS_OK);
    CHECK(memcmp(pixels, back, 2U * LENGTH) == 0);
    titellus_free(file);
    free(back);
    free(pixels);
}

/*
 * A black picture of 128 by 128 pixels. Its tree asks first whether the column is above the largest number, which none
 * is, and no other question is about columns. Only the leaf behind that one is not black.
 */
static void check_constant_column(void) {
    enum { SIDE = 128 };
    /* clang-format off */
    static const uint8_t file[] = {
    0xFF, 0x0A, 0x5F, 0xF0, 0x11, 0x09, 0x08, 0x00, 0x01, 0x28, 0x0D, 0x03, 0x6C, 0x05, 0x9F, 0x05, 0x60, 0x04, 0xCD,
    0xEF, 0x80, 0x10, 0x66, 0xFA, 0xC5, 0xA3, 0x6A, 0x84, 0x81, 0x18, 0xCC, 0x38, 0x00, 0x00, 0xC0, 0x6C, 0x4E, 0xF1,
    0x02, 0x17, 0x83, 0x4D, 0x5D, 0x30, 0x02, 0x10, 0x36, 0x80, 0x83, 0xF3, 0xFF, 0xFF, 0xFF, 0x87, 0x80, 0xA5, 0x52,
    0xFB, 0xFD, 0x7C, 0x5F, 0x1F, 0x9F, 0x5C, 0x9A, 0xF7, 0xF6, 0xF4, 0xF2, 0xF0, 0x7A, 0x3C, 0x49, 0x72, 0x77, 0x77,
    0x76, 0x75, 0x74, 0x73, 0x72, 0x71, 0x70, 0x3B, 0xD9, 0x38, 0x5D, 0x0E, 0xD7, 0x71, 0x74, 0x1F, 0xB6, 0x37, 0xB7,
    0x36, 0xB6, 0x35, 0xB5, 0x34, 0xB4, 0x33, 0xB3, 0x42, 0x19, 0x35, 0xB2, 0x31, 0xB1, 0x30, 0xB0, 0x9B, 0xAD, 0x46,
    0x9B, 0x74, 0x8E, 0xC9, 0x62, 0xB0, 0x4D, 0x2B, 0x28, 0xDF, 0xB0, 0xC6, 0x60, 0xDA, 0xD5, 0x97, 0x57, 0x17, 0xD7,
    0x96, 0x56, 0x16, 0xD6, 0x95, 0xBD, 0x05, 0x54, 0x15, 0xD5, 0x94, 0x54, 0x14, 0xD4, 0x93, 0x53, 0x13, 0xD3, 0x92,
    0x52, 0x12, 0xD2, 0xF1, 0x66, 0x97, 0x51, 0x11, 0xD1, 0x90, 0x50, 0x10, 0xD0, 0xCB, 0xD5, 0xE2, 0x45, 0x0C, 0xAD,
    0x54, 0x29, 0xD4, 0xC9, 0x54, 0xA2, 0xDB, 0x30, 0x8D, 0x44, 0x21, 0xD0, 0x65, 0x5C, 0x3F, 0x55, 0xD4, 0x24, 0x65,
    0xD6, 0x50, 0xD0, 0x52, 0x59, 0xE9, 0x08, 0x15, 0x0E, 0x3A, 0xE1, 0xC7, 0xA7, 0x87, 0x67, 0x47, 0x27, 0xCF, 0x12,
    0x05, 0xE7, 0xC6, 0xA6, 0x86, 0x66, 0x46, 0x26, 0x06, 0xE6, 0xC5, 0xA5, 0x85, 0x65, 0x45, 0x95, 0x92, 0x21, 0x05,
    0xE5, 0xC4, 0xA4, 0x84, 0x64, 0x44, 0x24, 0x04, 0xE4, 0xC3, 0xA3, 0x83, 0x63, 0xC3, 0xF1, 0x40, 0x23, 0x03, 0xE3,
    0xC2, 0xA2, 0x82, 0x62, 0x42, 0x22, 0x02, 0xE2, 0xC1, 0xA1, 0x81, 0x39, 0x7A, 0x66, 0x41, 0x21, 0x01, 0xE1, 0xC0,
    0xA0, 0x80, 0x60, 0x40, 0x20, 0x00, 0xE0, 0x7F, 0x77, 0xE0, 0xE9, 0x70, 0x36, 0x9A, 0x0C, 0xE6, 0x5E, 0x84, 0x60,
    0xA9, 0x50, 0x26, 0x92, 0x08, 0xE4, 0xF5, 0xB7, 0xE0, 0x68, 0x30, 0x16, 0x8A, 0x04, 0xE2, 0xF0, 0x8B, 0x61, 0x28,
    0x10, 0x06, 0x82, 0x00, 0x98, 0x37, 0xE3, 0x71, 0x1A, 0x66, 0xD1, 0x44, 0x19, 0x12, 0xE4, 0x30, 0x0A, 0xB5, 0x0B,
    0x62, 0x10, 0x02, 0x98, 0xBA, 0xE5, 0x98, 0x42, 0x6B, 0x68, 0x86, 0x08, 0x88, 0x42, 0x67, 0xA4, 0x9A, 0x67, 0x20,
    0x18, 0x11, 0x80, 0x03, 0xF6, 0x11, 0xC5, 0x44, 0x08, 0x21, 0x04, 0x51, 0x44, 0x44, 0x00, 0x00, 0x26, 0x00, 0x00,
    };
    /* clang-format on */
    static uint8_t rgba[SIDE * SIDE][4];
    static const uint8_t black[4] = {0U, 0U, 0U, 255U};
    for (uint32_t threads = 1; threads <= 3U; threads += 2U) {
        const titellus_options options = {.threads = threads};
        CHECK(titellus_read(file, sizeof file, &options, TITELLUS_RGBA, rgba[0], sizeof rgba / SIDE) == TITELLUS_OK);
        for (uint32_t i = 0; i < SIDE * SIDE; ++i) {
            CHECK(memcmp(rgba[i], black, sizeof black) == 0);
        }
    }
}

/* Any step but 1 leaves out the picture that takes the longest. */
int main(int count, char **arguments) {
    check_constant_column();
    if (step_of(count, arguments) == 1U) {
        check_narrow();
    }
    check_large_file();
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        check_file(&files[i]);
        check_cuts(&files[i]);
        check_limits(&files[i]);
        check_new(&files[i]);
    }
    static const uint8_t png[8] = {0x89U, 'P', 'N', 'G', 13U, 10U, 26U, 10U};
    titellus_info info;
    CHECK(titellus_read_info(png, sizeof png, &info) == TITELLUS_NOT_JXL);
    return 0;
}
