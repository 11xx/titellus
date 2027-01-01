#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "titellus.h"

/* Pictures without a likeness in nature, each of which one way of writing keeps small and the others do not. */
static uint32_t mix(uint32_t n) {
    n *= 0x9E3779B1U;
    n ^= n >> 16U;
    n *= 0x85EBCA77U;
    return n ^ n >> 15U;
}

/* Tiles of 128 by 96 pixels with a colour of their own for every four. */
static uint32_t draw_tiles(uint32_t x, uint32_t y) {
    return mix(x / 2U % 64U + 64U * (y / 2U % 48U));
}

/* Marks of two colours in cells, as letters are, which come again every 23 pixels and 19 rows. */
static uint32_t draw_marks(uint32_t x, uint32_t y) {
    const bool is_marked = x % 9U < 7U && y % 16U < 12U && (mix(x % 23U + 23U * (y % 19U) + 1U) & 4U) != 0U;
    return is_marked ? 0U : 0xFFFFFFU;
}

static uint32_t draw_few(uint32_t x, uint32_t y) {
    return mix((x % 17U + y % 19U * 17U) % 64U);
}

/* A slope of its own for each channel. */
static uint32_t draw_slopes(uint32_t x, uint32_t y) {
    return (x & 0xFFU) | (y & 0xFFU) << 8U | ((x + y) & 0xFFU) << 16U;
}

static uint32_t draw_ramp(uint32_t x, uint32_t y) {
    return ((x + y) & 0xFFU) * 0x10101U;
}

static uint32_t draw_dots(uint32_t x, uint32_t y) {
    return mix(mix(x + y * 511U + 13U) % 127U);
}

static void check_pattern(uint32_t (*draw)(uint32_t, uint32_t), uint32_t width, uint32_t height, size_t enough) {
    const size_t stride = (size_t)width * 3U;
    uint8_t *pixels = malloc(stride * height);
    uint8_t *again = malloc(stride * height);
    CHECK(pixels != NULL && again != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t colour = draw(x, y);
            for (uint32_t c = 0; c < 3U; ++c) {
                pixels[y * stride + (size_t)x * 3U + c] = (uint8_t)(colour >> (8U * c));
            }
        }
    }
    const titellus_picture picture = {.pixels = pixels, .stride = stride, .width = width, .height = height};
    const titellus_options options = {.threads = 2U};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&picture, &options, &file, &size) == TITELLUS_OK && size <= enough);
    CHECK(titellus_read(file, size, &options, TITELLUS_RGB, again, stride) == TITELLUS_OK);
    CHECK(memcmp(pixels, again, stride * height) == 0);
    titellus_free(file);
    free(pixels);
    free(again);
}

int main(void) {
    check_pattern(draw_tiles, 1024U, 1024U, 48000U); /* 940,000 in one piece */
    check_pattern(draw_marks, 1024U, 1024U, 8500U); /* 103,000 */
    check_pattern(draw_few, 1U, 32769U, 2600U); /* 101,000 */
    check_pattern(draw_ramp, 32769U, 1U, 5500U); /* 34,000 as a page */
    check_pattern(draw_slopes, 509U, 517U, 3200U); /* 17,000 as a photograph in a hurry */
    check_pattern(draw_dots, 1024U, 1U, 1500U); /* 3,300 as channels */
    check_pattern(draw_dots, 1U, 1024U, 1500U);
    check_pattern(draw_dots, 511U, 2U, 2600U);
    return 0;
}
