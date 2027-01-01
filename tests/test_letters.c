#include "letters.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"
#include "memory.h"
#include "titellus.h"

/*
 * Sheets of letters in many classes, whose pixels follow another rule for each kind of surroundings. So all of them
 * want leaves of their own in the tree, which readers want to be small. They do not allow a tiny sheet as many.
 */
enum {
    CLASSES = 7,
    OWN_COLOURS = 16, /* of each class */
    COLOURS = CLASSES * OWN_COLOURS,
};

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13U;
    *state ^= *state >> 17U;
    *state ^= *state << 5U;
    return *state >> 8U;
}

/* The place of a pixel among the colours of its class. */
static uint32_t choose_place(const uint16_t *up, uint32_t left, uint32_t x, uint32_t width, uint32_t *random) {
    const uint32_t north = up[x];
    const uint32_t corner = (x > 0U) ? up[x - 1U] : left;
    const uint32_t right = (x + 1U < width) ? up[x + 1U] : north;
    const uint32_t kind = (left == corner ? 1U : 0U) | (corner == north ? 2U : 0U) | (north == right ? 4U : 0U) |
                          (left == 0U ? 8U : 0U) | (north == 0U ? 16U : 0U);
    if (next_random(random) % 10U == 0U) {
        return next_random(random) % 4U;
    }
    if (kind == 24U || kind == 27U) {
        return 3U;
    }
    return (__builtin_popcount(kind) % 2 == 0) ? (left == 0U ? north : left) : 0U;
}

static void check_sheet(tit_pool *pool, uint32_t width, uint32_t height, uint32_t dim, bool is_refused) {
    const size_t pixels = (size_t)width * height;
    uint16_t *places = malloc(pixels * sizeof *places);
    uint8_t *read = malloc(pixels * 4U);
    int32_t palette[3U * COLOURS]; /* all of red first */
    uint32_t starts[CLASSES];
    tit_stretch stretches[CLASSES];
    CHECK(places != NULL && read != NULL);
    for (uint32_t i = 0; i < COLOURS; ++i) {
        palette[i] = (int16_t)(i * 2U);
        palette[COLOURS + i] = (int16_t)(255U - i);
        palette[2U * COLOURS + i] = (int16_t)(i * 7U % 256U);
    }
    for (uint32_t c = 0; c < CLASSES; ++c) {
        starts[c] = c * OWN_COLOURS;
        stretches[c] = (tit_stretch){.end = (uint32_t)((uint64_t)(c + 1U) * height / CLASSES), .pixel_class = c};
    }
    uint32_t random = width * height;
    for (uint32_t y = 0; y < height; ++y) {
        uint16_t *row = places + (size_t)y * width;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t noise = next_random(&random) % 6U;
            row[x] =
                (uint16_t)((y % 3U != 1U) ? (noise < 3U ? noise : 0U)
                                          : choose_place(row - width, (x > 0U) ? row[x - 1U] : row[-(int32_t)width], x,
                                                         width, &random));
        }
    }
    for (uint32_t y = 0, c = 0; y < height; ++y) {
        c += (y >= stretches[c].end) ? 1U : 0U;
        for (uint32_t x = 0; x < width; ++x) {
            places[(size_t)y * width + x] += (uint16_t)starts[c];
        }
    }
    const tit_letters letters = {
        .frame = {.kind = TIT_FRAME_PICTURE, .width = width, .height = height, .group_dim = dim},
        .places = places,
        .palette = palette,
        .colours = COLOURS,
        .starts = starts,
        .stretches = stretches,
        .classes = CLASSES,
    };
    tit_file frames = {0};
    tit_file file = {0};
    tit_bits header = {0};
    CHECK(tit_add_letters(&frames, pool, &letters) && frames.is_refused == is_refused);
    if (is_refused) {
        free(read);
        free(places);
        return;
    }
    const tit_format format = tit_usual_format(false);
    CHECK(tit_put_file_header(&header, pool, width, height, &format, &frames) && tit_add_bits(&file, &header));
    CHECK(tit_add_parts(&file, frames.parts, frames.count));
    size_t size = 0;
    uint8_t *data = tit_join_file(pool, &file, &size);
    CHECK(data != NULL && titellus_read(data, size, NULL, TITELLUS_RGBA, read, (size_t)width * 4U) == TITELLUS_OK);
    for (size_t i = 0; i < pixels; ++i) {
        const int32_t *colour = palette + places[i];
        const uint8_t rgba[4] = {(uint8_t)colour[0], (uint8_t)colour[COLOURS], (uint8_t)colour[2U * COLOURS], 255U};
        CHECK(memcmp(rgba, read + i * 4U, sizeof rgba) == 0);
    }
    free(data);
    free(read);
    free(places);
}

/*
 * A page with a narrow word in each of several bands of colours, whose sheet has a class for each. With few colours
 * the sheet is a frame of its own, with many it is refused and the page has to do without. A smaller page would be
 * tried in one piece too.
 */
static void check_page(uint32_t colours, uint32_t frames) {
    enum { PAGE_WIDTH = 2816, PAGE_HEIGHT = 384, WORD_WIDTH = 5, WORD_HEIGHT = 162, APART = 32, MARGIN = 16 };
    uint8_t *pixels = calloc((size_t)PAGE_WIDTH * PAGE_HEIGHT, 3U);
    CHECK(pixels != NULL);
    uint32_t random = WORD_HEIGHT * 31U + colours;
    for (uint32_t c = 0; c < CLASSES; ++c) {
        uint16_t places[WORD_HEIGHT][WORD_WIDTH];
        for (uint32_t y = 0; y < WORD_HEIGHT; ++y) {
            for (uint32_t x = 0; x < WORD_WIDTH; ++x) {
                uint32_t place = next_random(&random) % colours;
                if ((y + WORD_HEIGHT * c) % 128U % 3U == 1U && y > 0U) {
                    place = choose_place(places[y - 1U], (x == 0U) ? places[y - 1U][0] : places[y][x - 1U], x,
                                         WORD_WIDTH, &random);
                }
                place = (x == 0U && place == 0U) ? 1U : place;
                places[y][x] = (uint16_t)place;
                if (place != 0U) {
                    uint8_t *rgb = pixels + ((size_t)(y + MARGIN) * PAGE_WIDTH + MARGIN + APART * c + x) * 3U;
                    rgb[0] = (uint8_t)(31U * c + 7U * place);
                    rgb[1] = (uint8_t)(251U - 37U * place);
                    rgb[2] = (uint8_t)(c * 47U + place * 73U);
                }
            }
        }
    }
    const titellus_picture page = {.pixels = pixels,
                                   .stride = (size_t)PAGE_WIDTH * 3U,
                                   .width = PAGE_WIDTH,
                                   .height = PAGE_HEIGHT,
                                   .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    CHECK(count_frames(file, size) == frames);
    uint8_t *read = malloc((size_t)PAGE_WIDTH * PAGE_HEIGHT * 3U);
    CHECK(read != NULL);
    CHECK(titellus_read(file, size, NULL, TITELLUS_RGB, read, page.stride) == TITELLUS_OK);
    CHECK(memcmp(read, pixels, (size_t)PAGE_WIDTH * PAGE_HEIGHT * 3U) == 0);
    titellus_free(file);
    free(read);
    free(pixels);
}

/* Any step but 1 leaves out the largest sheet, which takes far longer than all others. */
int main(int count, char **arguments) {
    const uint32_t left_out = (step_of(count, arguments) > 1U) ? 1U : 0U;
    check_page(3U, 2U);
    check_page(12U, 1U);
    static const uint32_t sizes[][3] = {
        {16U, 112U, 128U}, {16U, 28U, 128U},   {64U, 448U, 128U},    {129U, 7U, 128U},
        {20U, 133U, 128U}, {256U, 251U, 256U}, {512U, 65000U, 128U},
    };
    for (uint32_t i = 0; i < sizeof sizes / sizeof *sizes - left_out; ++i) {
        tit_pool *pool = tit_pool_open(4U, 4U, NULL); /* which owns what is left when it is closed */
        CHECK(pool != NULL);
        check_sheet(pool, sizes[i][0], sizes[i][1], sizes[i][2], false);
        check_sheet(pool, 10U, 135U, TIT_MIN_GROUP_DIM, true);
        tit_pool_close(pool);
    }
    return 0;
}
