#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "titellus.h"

/*
 * Drawings whose groups threads read in turns, while one of them reads the palette that all share. Whatever their
 * number, the same pixels have to come out of a sound file, and the same answer out of a broken one.
 */
enum {
    WIDTH = 700,
    HEIGHT = 900,
    THREADS = 8,
    BROKEN = 20,
    STRIDE = WIDTH * 4,
};

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    return v ^ v >> 16U;
}

/* Blocks in one of so many colours, which are all over the picture, or others in each part of it. */
static void fill(uint8_t *pixels, uint32_t colours, bool is_apart) {
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint32_t part = is_apart ? 1U + y / 128U * 16U + x / 128U : 0U;
            const uint32_t colour = mix(1U + part * colours + mix(x / 3U + y / 2U * WIDTH) % colours);
            memcpy(pixels + (size_t)y * STRIDE + (size_t)x * 4U, &colour, sizeof colour);
        }
    }
}

static titellus_status read_part(const uint8_t *file, size_t size, uint32_t threads, titellus_rectangle r,
                                 uint8_t *pixels) {
    const titellus_options options = {.threads = threads};
    titellus_reader *reader = NULL;
    titellus_status status = titellus_reader_open(file, size, &options, &reader);
    if (status == TITELLUS_OK) {
        status = titellus_reader_read(reader, r, TITELLUS_RGBA, pixels, STRIDE);
    }
    titellus_reader_close(reader);
    return status;
}

static void check_sound(const uint8_t *file, size_t size, const uint8_t *pixels, uint8_t *back, uint32_t step) {
    const titellus_rectangle parts[] = {
        {0U, 0U, WIDTH, HEIGHT}, {0U, 0U, WIDTH, HEIGHT}, {131U, 77U, 500U, 700U}, {600U, 890U, 100U, 10U}};
    for (uint32_t threads = 1; threads <= THREADS; /* 1, 2, 3, 5, 8, or the first and the last of them */
         threads += (step == 1U) ? (threads + 1U) / 2U : THREADS - 1U) {
        for (size_t i = 0; i < sizeof parts / sizeof *parts; ++i) {
            const titellus_rectangle r = parts[i];
            CHECK(read_part(file, size, threads, r, back) == TITELLUS_OK);
            for (uint32_t y = 0; y < r.height; ++y) {
                const uint8_t *row = pixels + (size_t)(r.top + y) * STRIDE + (size_t)r.left * 4U;
                CHECK(memcmp(back + (size_t)y * STRIDE, row, (size_t)r.width * 4U) == 0);
            }
        }
    }
}

/* Changes a byte at a time, more often near the start, where the palette is. */
static void check_broken(uint8_t *file, size_t size, uint8_t *one, uint8_t *many, uint32_t step) {
    const titellus_rectangle whole = {0U, 0U, WIDTH, HEIGHT};
    for (uint32_t i = 0; i < BROKEN; i += step) {
        const size_t at = mix(i + 1U) % ((i % 2U == 0U) ? size / 8U : size);
        const uint8_t change = (uint8_t)(1U << mix(i + 77U) % 8U);
        file[at] ^= change;
        const titellus_status status = read_part(file, size, 1U, whole, one);
        CHECK((read_part(file, size, 4U, whole, many) == TITELLUS_OK) == (status == TITELLUS_OK));
        CHECK(status != TITELLUS_OK || memcmp(one, many, (size_t)STRIDE * HEIGHT) == 0);
        file[at] ^= change;
    }
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    uint8_t *pixels = malloc((size_t)STRIDE * HEIGHT);
    uint8_t *one = malloc((size_t)STRIDE * HEIGHT);
    uint8_t *many = malloc((size_t)STRIDE * HEIGHT);
    CHECK(pixels != NULL && one != NULL && many != NULL);
    for (uint32_t i = 0; i < 3U; i += step) {
        fill(pixels, (i == 0U) ? 9000U : 200U, i == 2U);
        const titellus_picture picture = {
            .pixels = pixels, .stride = STRIDE, .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGBA};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
        check_sound(file, size, pixels, one, step);
        check_broken(file, size, one, many, step);
        titellus_free(file);
    }
    free(pixels);
    free(one);
    free(many);
    return 0;
}
