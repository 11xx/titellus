/* For MAP_ANONYMOUS, which the strict names of C11 leave out. */
#define _DEFAULT_SOURCE

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "check.h"
#include "titellus.h"

/* What lies between the rows of a caller is not the library's to touch: here each row ends where memory does. */
enum { ROWS = 13 };

typedef enum subject {
    NOISE,
    SLOPE,
    TILES, /* of four colours */
    LETTERS,
    SUBJECTS,
} subject;

typedef struct guarded {
    uint8_t *memory;
    size_t size;
    uint8_t *pixels;
    size_t stride;
} guarded;

static guarded open_rows(size_t row_bytes) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t room = (row_bytes + page - 1U) / page * page;
    guarded g = {.size = ROWS * (room + page) + page, .stride = room + page};
    void *memory = mmap(NULL, g.size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(memory != MAP_FAILED);
    g.memory = memory;
    for (size_t y = 0; y < ROWS; ++y) {
        CHECK(mprotect(g.memory + page + y * g.stride, room, PROT_READ | PROT_WRITE) == 0);
    }
    g.pixels = g.memory + page + room - row_bytes;
    return g;
}

static uint8_t draw_sample(subject kind, uint32_t x, uint32_t y, uint32_t channel, uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    switch (kind) {
    case NOISE:
        return (uint8_t)(*random >> 24U);
    case SLOPE:
        return (uint8_t)(x * 3U + y * 2U + (*random >> 30U));
    case TILES:
        return (uint8_t)(((x / 7U) ^ (y / 5U)) % 4U * 85U);
    default:
        return (y % 8U < 5U && x % 6U < 4U) ? (uint8_t)(((x % 6U) ^ (y % 8U)) * 10U + channel) : UINT8_MAX;
    }
}

static void check_rows(uint32_t width, titellus_layout layout, uint32_t channels, subject kind) {
    const size_t row_bytes = (size_t)width * channels;
    const guarded from = open_rows(row_bytes);
    const guarded to = open_rows(row_bytes);
    uint32_t random = width;
    for (uint32_t y = 0; y < ROWS; ++y) {
        for (size_t i = 0; i < row_bytes; ++i) {
            const uint32_t x = (uint32_t)(i / channels);
            from.pixels[y * from.stride + i] = draw_sample(kind, x, y, (uint32_t)(i % channels), &random);
        }
    }
    const titellus_picture picture = {
        .pixels = from.pixels, .stride = from.stride, .width = width, .height = ROWS, .layout = layout};
    const titellus_options options = {.threads = 1U};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&picture, &options, &file, &size) == TITELLUS_OK);
    CHECK(titellus_read(file, size, &options, layout, to.pixels, to.stride) == TITELLUS_OK);
    for (size_t y = 0; y < ROWS; ++y) {
        CHECK(memcmp(from.pixels + y * from.stride, to.pixels + y * to.stride, row_bytes) == 0);
    }
    titellus_free(file);
    CHECK(munmap(from.memory, from.size) == 0 && munmap(to.memory, to.size) == 0);
}

int main(void) {
    static const uint32_t widths[] = {1, 2, 3, 5, 8, 15, 17, 23, 31, 33, 40, 47, 55, 63, 64, 65, 70, 129, 257, 1400};
    static const struct {
        titellus_layout layout;
        uint32_t channels; /* bytes of a pixel */
    } layouts[] = {{TITELLUS_RGB, 3}, {TITELLUS_BGR, 3}, {TITELLUS_RGBA, 4}, {TITELLUS_GREY, 1}, {TITELLUS_RGB16, 6}};
    for (size_t w = 0; w < sizeof widths / sizeof *widths; ++w) {
        for (size_t l = 0; l < sizeof layouts / sizeof *layouts; ++l) {
            for (uint32_t kind = 0; kind < SUBJECTS; ++kind) {
                check_rows(widths[w], layouts[l].layout, layouts[l].channels, (subject)kind);
            }
        }
    }
    return 0;
}
