#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"
#include "titellus.h"

/* Pictures of up to 16,384 pixels, which are written with a tree of their own. */

typedef enum subject {
    DISC, /* an icon with a soft edge on a clear ground */
    SLOPES, /* that no pixel repeats */
    STRIPES, /* of a few colours */
    NOISE,
    HIDDEN, /* colours that nobody sees, as alpha is 0 */
    COLUMNS, /* one colour each, so that a palette may be as large as the picture */
    TILES, /* of 8 by 8 pixels of noise */
    STAMPS, /* small, all alike and half clear */
    SUBJECTS,
} subject;

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

static void draw_pixel(subject kind, uint32_t x, uint32_t y, uint32_t side, uint32_t *random, uint8_t pixel[4]) {
    const int32_t dx = (int32_t)(2U * x) - (int32_t)side;
    const int32_t dy = (int32_t)(2U * y) - (int32_t)side;
    const int32_t edge = (int32_t)(side * side) - dx * dx - dy * dy;
    const uint8_t shade = (uint8_t)((edge <= 0) ? 0 : (edge >= 255) ? 255 : edge);
    uint32_t noise = next(random);
    switch (kind) {
    case DISC:
        memcpy(pixel, (const uint8_t[4]){40U, 120U, (uint8_t)(200U + y % 32U), shade}, 4U);
        break;
    case SLOPES:
        memcpy(pixel, (const uint8_t[4]){(uint8_t)x, (uint8_t)y, (uint8_t)(x * y >> 4U), 255U}, 4U);
        break;
    case STRIPES:
        memcpy(pixel, (const uint8_t[4]){(uint8_t)((x + y) / 5U % 3U * 100U), 10U, (uint8_t)(y / 9U * 7U), 255U}, 4U);
        break;
    case NOISE:
        memcpy(pixel, &noise, 3U);
        pixel[3] = (uint8_t)(noise >> 5U);
        break;
    case COLUMNS:
        memcpy(pixel, (const uint8_t[4]){(uint8_t)(x * 37U), (uint8_t)(x * 101U >> 3U), (uint8_t)(x * x), 255U}, 4U);
        break;
    case TILES:
        noise = (y % 8U * 8U + x % 8U + 1U) * 2654435761U;
        memcpy(pixel,
               (const uint8_t[4]){(uint8_t)(noise >> 8U), (uint8_t)(noise >> 16U), (uint8_t)(noise >> 24U), 255U}, 4U);
        break;
    case STAMPS:
        memcpy(pixel,
               (const uint8_t[4]){(uint8_t)(x % 9U * 28U), (uint8_t)(y % 7U * 32U), (uint8_t)((x + y) % 3U * 127U),
                                  (uint8_t)((x + y) % 2U * 255U)},
               4U);
        break;
    default:
        memcpy(pixel, &noise, 3U);
        pixel[3] = 0U;
    }
}

static size_t check_subject(subject kind, uint32_t width, uint32_t height, titellus_layout layout) {
    const uint32_t channels = (layout == TITELLUS_RGB) ? 3U : 4U;
    const size_t stride = (size_t)width * channels;
    uint8_t *pixels = malloc(stride * height);
    uint8_t *back = malloc(stride * height);
    CHECK(pixels != NULL && back != NULL);
    uint32_t random = width * 31U + height;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t pixel[4];
            draw_pixel(kind, x, y, (width < height) ? width : height, &random, pixel);
            memcpy(pixels + y * stride + (size_t)x * channels, pixel, channels);
        }
    }
    const titellus_picture picture = {
        .pixels = pixels, .stride = stride, .width = width, .height = height, .layout = layout};
    uint8_t *files[2] = {NULL};
    size_t sizes[2] = {0};
    for (uint32_t i = 0; i < 2U; ++i) {
        const titellus_options options = {.threads = 1U + 3U * i};
        CHECK(titellus_write(&picture, &options, &files[i], &sizes[i]) == TITELLUS_OK);
    }
    CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
    CHECK(count_frames(files[0], sizes[0]) == 1U || kind == TILES || kind == STAMPS);
    CHECK(titellus_read(files[0], sizes[0], NULL, layout, back, stride) == TITELLUS_OK);
    CHECK(memcmp(pixels, back, stride * height) == 0);
    titellus_free(files[0]);
    titellus_free(files[1]);
    free(pixels);
    free(back);
    return sizes[0];
}

static void check_sizes(uint32_t step) {
    static const uint32_t sides[][2] = {{1, 1},    {1, 2},     {2, 1},     {3, 5},   {16, 16}, {1024, 1},
                                        {1, 1024}, {1024, 16}, {128, 128}, {200, 3}, {200, 4}};
    static const titellus_layout layouts[] = {TITELLUS_RGB, TITELLUS_RGBA, TITELLUS_BGRA};
    enum { SIDES = sizeof sides / sizeof *sides, LAYOUTS = sizeof layouts / sizeof *layouts };
    for (uint32_t i = 0; i < SUBJECTS * SIDES * LAYOUTS; i += step) {
        const uint32_t *side = sides[i / LAYOUTS % SIDES];
        (void)check_subject((subject)(i / LAYOUTS / SIDES), side[0], side[1], layouts[i % LAYOUTS]);
    }
}

/* Files that are larger than this have lost what the tree is for, or the copies where a small part tells all. */
static void check_gain(void) {
    enum { SIDE = 128, DISC_BYTES = 800, SLOPES_BYTES = 2900, STRIPES_BYTES = 300, COLUMNS_BYTES = 400 };
    enum { FEW = 32, FEW_TILES_BYTES = 520, TILES_BYTES = 700, WIDE = 1024, LOW = 16, STAMPS_BYTES = 2500 };
    CHECK(check_subject(DISC, SIDE, SIDE, TITELLUS_RGBA) < DISC_BYTES);
    CHECK(check_subject(SLOPES, SIDE, SIDE, TITELLUS_RGB) < SLOPES_BYTES);
    CHECK(check_subject(STRIPES, SIDE, SIDE, TITELLUS_RGB) < STRIPES_BYTES);
    CHECK(check_subject(COLUMNS, SIDE, SIDE, TITELLUS_RGB) < COLUMNS_BYTES);
    CHECK(check_subject(TILES, FEW, FEW, TITELLUS_RGB) < FEW_TILES_BYTES);
    CHECK(check_subject(TILES, SIDE, SIDE, TITELLUS_RGB) < TILES_BYTES);
    CHECK(check_subject(STAMPS, WIDE, LOW, TITELLUS_RGBA) < STAMPS_BYTES);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_sizes(step);
    check_gain();
    return 0;
}
