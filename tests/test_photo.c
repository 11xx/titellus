#include "photo.h"
#include "learned_groups.h"
#include "photo_pairs.h"
#include "photo_quick.h"
#include "photo_rows.h"
#include "photo_ways.h"

#include <string.h>

#include "check.h"
#include "cpu.h"
#include "memory.h"
#include "titellus.h"

/* Bytes must not depend on vector instructions or on the number of threads. */
typedef enum drawing {
    DRAW_FLAT,
    DRAW_NOISE,
    DRAW_EXTREME_NOISE,
    DRAW_CHECKERBOARD,
    DRAW_SLOPES,
    DRAW_BOXES,
    DRAW_PATCHWORK, /* so many kinds of surroundings that the tree reaches its limit */
} drawing;

enum {
    DRAWINGS = DRAW_PATCHWORK + 1,
    QUICK_ENOUGH = 1 << 14, /* pixels for which the format allows the trees of the quick ways */
};

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13U;
    *state ^= *state >> 17U;
    *state ^= *state << 5U;
    return *state;
}

/* Waves under noise. How large both are, and how alike the channels, changes from place to place. */
static uint8_t draw_patch(uint32_t x, uint32_t y, uint32_t channel, uint32_t *random) {
    const uint32_t noise = next_random(random) & ((2U << (x / 37U + y / 11U) % 7U) - 1U);
    const uint32_t wave = (x * (x / 64U % 5U) + y * (y / 32U % 7U) + (x / 23U % 3U) * channel * x) & 255U;
    return (uint8_t)((((wave < 128U) ? wave : 255U - wave) + noise) & 255U);
}

static uint8_t draw(drawing kind, uint32_t x, uint32_t y, uint32_t channel, uint32_t *random) {
    switch (kind) {
    case DRAW_FLAT:
        return (uint8_t)(40U * channel);
    case DRAW_NOISE:
        return (uint8_t)next_random(random);
    case DRAW_EXTREME_NOISE:
        return (next_random(random) & 64U) != 0U ? 255U : 0U;
    case DRAW_CHECKERBOARD:
        return ((x ^ y ^ channel) & 1U) != 0U ? 255U : 0U;
    case DRAW_SLOPES:
        return (uint8_t)((x * (channel + 1U) + y * 2U) / 3U + (next_random(random) & 3U));
    case DRAW_BOXES:
        return (uint8_t)(((x / 50U + y / 30U) & 1U) * (x * y >> channel));
    case DRAW_PATCHWORK:
        return draw_patch(x, y, channel, random);
    }
    return 0U;
}

static bool is_same(const tit_photo *a, const tit_photo *b) {
    bool same = a->group_count == b->group_count && a->shared.size == b->shared.size &&
                (a->shared.size == 0U || memcmp(a->shared.data, b->shared.data, a->shared.size) == 0);
    for (uint32_t i = 0; same && i < a->group_count; ++i) {
        same = a->groups[i].size == b->groups[i].size &&
               memcmp(a->groups[i].data, b->groups[i].data, a->groups[i].size) == 0;
    }
    return same;
}

/* What a file with these pixels shows: a reader keeps the samples of a cell between 0 and 255. */
static uint8_t shown(const tit_pixels *p, uint32_t x, uint32_t y, uint32_t channel) {
    if (channel == 3U && !p->has_alpha) {
        return 255U;
    }
    if (p->view != NULL) {
        return p->view->pixels[y * p->view->stride + (size_t)x * p->view->bytes + channel];
    }
    const uint32_t sample = (channel < 3U) ? p->cells[y][x] >> (9U * channel) & 511U : 0U;
    return (uint8_t)((sample < 256U) ? sample : 0U);
}

/* Puts a file around the sections, reads it and compares it with the picture. */
static void check_reading(const tit_photo *photo, const tit_pixels *p, uint32_t group_dim) {
    tit_file frames = {0};
    tit_file file = {0};
    tit_bits header = {0};
    const tit_frame frame = {
        .kind = TIT_FRAME_PICTURE,
        .width = p->width,
        .height = p->height,
        .group_dim = group_dim,
        .has_alpha = p->has_alpha,
        .shared = photo->shared,
        .groups = photo->groups,
    };
    CHECK(tit_add_frame(&frames, &frame));
    const tit_format format = tit_usual_format(p->has_alpha);
    CHECK(tit_put_file_header(&header, NULL, p->width, p->height, &format, &frames) && tit_add_bits(&file, &header));
    CHECK(tit_add_parts(&file, frames.parts, frames.count));
    tit_pool *pool = tit_pool_open(1U, 1U, NULL);
    size_t size = 0;
    uint8_t *data = tit_join_file(pool, &file, &size);
    const size_t stride = (size_t)p->width * 4U;
    uint8_t *read = malloc(stride * p->height);
    CHECK(data != NULL && read != NULL);
    const titellus_options options = {.threads = 1U};
    CHECK(titellus_read(data, size, &options, TITELLUS_RGBA, read, stride) == TITELLUS_OK);
    for (uint32_t y = 0; y < p->height; ++y) {
        for (uint32_t x = 0; x < p->width; ++x) {
            for (uint32_t c = 0; c < 4U; ++c) {
                CHECK(read[y * stride + (size_t)x * 4U + c] == shown(p, x, y, c));
            }
        }
    }
    free(read);
    free(data);
    tit_pool_close(pool);
    tit_drop(header.data);
    tit_drop(file.parts);
    tit_drop((void *)(uintptr_t)frames.parts[0].data); /* the header of the frame */
    tit_drop(frames.parts);
}

static void check_pairs(tit_pool *one, tit_pool *many, const tit_pixels *p, uint32_t group_dim) {
    tit_photo plain;
    tit_photo fast;
    tit_photo shared_out;
    const bool no_vectors = !tit_cpu_has_vectors();
    const tit_pairs_result result = tit_photo_code_pairs(&plain, one, p, group_dim, true, true);
    CHECK(result != TIT_PAIRS_NO_MEMORY);
    CHECK(tit_photo_code_pairs(&fast, one, p, group_dim, no_vectors, true) == result);
    CHECK(tit_photo_code_pairs(&shared_out, many, p, group_dim, no_vectors, true) == result);
    if (result != TIT_PAIRS_DONE) {
        return;
    }
    CHECK(is_same(&plain, &fast));
    CHECK(is_same(&plain, &shared_out));
    if ((size_t)p->width * p->height >= QUICK_ENOUGH) {
        check_reading(&plain, p, group_dim);
    }
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    tit_photo_release(&shared_out);
}

/* The quick ways are meant for large pictures, but have to work for all. */
static void check_quick(tit_pool *one, tit_pool *many, const tit_pixels *p, uint32_t group_dim) {
    tit_photo plain;
    tit_photo fast;
    tit_photo shared_out;
    const bool no_vectors = !tit_cpu_has_vectors();
    if (!p->has_alpha) {
        check_pairs(one, many, p, group_dim);
    }
    CHECK(tit_photo_code_quickly(&plain, one, p, group_dim, true));
    CHECK(tit_photo_code_quickly(&fast, one, p, group_dim, no_vectors));
    CHECK(tit_photo_code_quickly(&shared_out, many, p, group_dim, no_vectors));
    CHECK(is_same(&plain, &fast));
    CHECK(is_same(&plain, &shared_out));
    if ((size_t)p->width * p->height >= QUICK_ENOUGH) {
        check_reading(&plain, p, group_dim);
    }
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    tit_photo_release(&shared_out);
}

/* Channels of sheets that were written with the gradient alone, and those that were not. */
static uint32_t light_channels;
static uint32_t weighed_channels;

static void check_sheet(tit_pool *one, tit_pool *many, const tit_pixels *p) {
    bool is_light[3][TIT_PHOTO_CHANNELS];
    const bool no_vectors = !tit_cpu_has_vectors();
    CHECK(tit_photo_choose_ways(is_light[0], one, p, TIT_MIN_GROUP_DIM, true));
    CHECK(tit_photo_choose_ways(is_light[1], one, p, TIT_MIN_GROUP_DIM, no_vectors));
    CHECK(tit_photo_choose_ways(is_light[2], many, p, TIT_MIN_GROUP_DIM, no_vectors));
    CHECK(memcmp(is_light[0], is_light[1], sizeof *is_light) == 0);
    CHECK(memcmp(is_light[0], is_light[2], sizeof *is_light) == 0);
    for (uint32_t c = 0; c < 3U; ++c) {
        light_channels += is_light[0][c] ? 1U : 0U;
        weighed_channels += is_light[0][c] ? 0U : 1U;
    }
    tit_photo plain;
    tit_photo fast;
    tit_photo shared_out;
    CHECK(tit_photo_code_plainly(&plain, one, p, TIT_MIN_GROUP_DIM));
    CHECK(tit_photo_code(&fast, one, p, TIT_MIN_GROUP_DIM));
    CHECK(tit_photo_code(&shared_out, many, p, TIT_MIN_GROUP_DIM));
    CHECK(is_same(&plain, &fast));
    CHECK(is_same(&plain, &shared_out));
    check_reading(&plain, p, TIT_MIN_GROUP_DIM);
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    tit_photo_release(&shared_out);
}

static void check_rgba(tit_pool *one, tit_pool *many, const tit_pixels *p) {
    tit_photo plain;
    tit_photo fast;
    tit_photo shared_out;
    CHECK(tit_photo_code_plainly(&plain, one, p, TIT_MIN_GROUP_DIM));
    CHECK(tit_photo_code(&fast, one, p, TIT_MIN_GROUP_DIM));
    CHECK(tit_photo_code(&shared_out, many, p, TIT_MIN_GROUP_DIM));
    CHECK(is_same(&plain, &fast));
    CHECK(is_same(&plain, &shared_out));
    check_reading(&plain, p, TIT_MIN_GROUP_DIM);
    check_quick(one, many, p, TIT_MIN_GROUP_DIM);
    if (!p->has_alpha) {
        uint32_t *cells = malloc((size_t)p->width * p->height * sizeof *cells);
        const uint32_t **rows = malloc(p->height * sizeof *rows);
        CHECK(cells != NULL && rows != NULL);
        for (uint32_t y = 0; y < p->height; ++y) {
            rows[y] = cells + (size_t)y * p->width;
            for (uint32_t x = 0; x < p->width; ++x) {
                const uint32_t v = tit_view_pixel(p->view, x, y);
                cells[(size_t)y * p->width + x] = (v & 255U) | (v >> 8U & 255U) << 9U | (v >> 16U & 255U) << 18U;
            }
        }
        const tit_pixels q = {.cells = rows, .width = p->width, .height = p->height, .pace = p->pace};
        check_sheet(one, many, &q);
        check_quick(one, many, &q, TIT_MIN_GROUP_DIM);
        free(rows);
        free(cells);
    }
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    tit_photo_release(&shared_out);
}

/* Differences from another picture, some of which leave the range that the colour transforms can take. */
static void check_signed_cells(tit_pool *one, tit_pool *many, uint32_t width, uint32_t height, uint32_t mask) {
    uint32_t *cells = malloc((size_t)width * height * sizeof *cells);
    const uint32_t **rows = malloc(height * sizeof *rows);
    CHECK(cells != NULL && rows != NULL);
    uint32_t random = 99U;
    for (uint32_t y = 0; y < height; ++y) {
        rows[y] = cells + (size_t)y * width;
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t cell = 0;
            for (uint32_t c = 0; c < 3U && (x / 40U) % 2U != 0U; ++c) {
                const uint32_t difference = (next_random(&random) & mask) - (mask >> 1U);
                cell |= (difference & 511U) << (9U * c);
            }
            cells[(size_t)y * width + x] = cell;
        }
    }
    for (uint32_t alpha = 0; alpha < 2U; ++alpha) {
        const tit_pixels p = {.cells = rows, .width = width, .height = height, .has_alpha = alpha != 0U};
        tit_photo plain;
        tit_photo fast;
        CHECK(tit_photo_code_plainly(&plain, one, &p, tit_photo_group_dim(&p)));
        CHECK(tit_photo_code(&fast, many, &p, tit_photo_group_dim(&p)));
        CHECK(is_same(&plain, &fast));
        check_reading(&plain, &p, tit_photo_group_dim(&p));
        check_quick(one, many, &p, TIT_MAX_GROUP_DIM);
        tit_photo_release(&plain);
        tit_photo_release(&fast);
    }
    free(rows);
    free(cells);
}

enum { PROBED_ROWS = 4 }; /* of each group in a sheet like the next one */

/*
 * A sheet whose last group, which is not probed, has the largest changes there are in every pixel, on a level where the
 * others have made their code as long as codes get.
 */
static int32_t change_at(uint32_t group, uint32_t x, uint32_t y) {
    static const int32_t rare[] = {-1, 1, 2, 3, 4, 8, 16, 32, 32};
    if (group == 32U) {
        return ((x ^ y) & 1U) == 0U ? 510 : -510;
    }
    bool is_probed = false;
    bool is_above = false; /* the row above one that is */
    for (uint32_t i = 0; i < PROBED_ROWS; ++i) {
        const uint32_t row = tit_photo_sampled_row(group, i, PROBED_ROWS, 256U);
        is_probed = is_probed || y == row;
        is_above = is_above || y + 1U == row;
    }
    const int32_t large = (x & 1U) != 0U ? -200 : 200;
    if (is_above && !is_probed) {
        return large;
    }
    if (!is_probed) {
        return (y & 1U) != 0U ? large : -large;
    }
    if (y != 0U && group == 1U && x == 1U) {
        return large + (y < 64U ? 128 : 256);
    }
    return large + rare[__builtin_ctz(x + 1U)];
}

static void check_long_numbers(tit_pool *one, tit_pool *many) {
    enum {
        SIDE = 256,
        GROUPS = 33,
        LONGEST = 25, /* bits of a number: a code of 15 and 10 behind it */
    };
    uint32_t *cells = malloc((size_t)GROUPS * SIDE * SIDE * sizeof *cells);
    const uint32_t *rows[SIDE];
    CHECK(cells != NULL);
    for (uint32_t y = 0; y < SIDE; ++y) {
        uint32_t *row = cells + (size_t)y * GROUPS * SIDE;
        rows[y] = row;
        for (uint32_t x = 0; x < GROUPS * SIDE; ++x) {
            const int32_t change = change_at(x / SIDE, x % SIDE, y);
            const int32_t half = -(change >> 1);
            const uint32_t red = (uint32_t)half & 511U;
            row[x] = red | red << 9U | ((uint32_t)(change + half) & 511U) << 18U;
        }
    }
    const tit_pixels p = {.cells = rows, .width = GROUPS * SIDE, .height = SIDE};
    check_quick(one, many, &p, SIDE);
    tit_photo quick;
    CHECK(tit_photo_code_quickly(&quick, one, &p, SIDE, true));
    CHECK(quick.groups[GROUPS - 1].size > (size_t)SIDE * SIDE * (LONGEST - 1U) / 8U); /* all but the first ones */
    tit_photo_release(&quick);
    free(cells);
}

/*
 * Changes of blue against green that lead a stream to the highest state there is, just where a number comes that is
 * certain. Such a number never makes a state give up bits.
 */
static void check_highest_state(tit_pool *one, tit_pool *many) {
    static const char changes[] = "2221222201212222120010021021220212211021222022211012220221102111001221111212111122"
                                  "1100002222122021112022";
    enum { WIDTH = sizeof changes - 1 };
    uint8_t rgb[WIDTH][3];
    uint32_t blue = 0;
    for (uint32_t x = 0; x < WIDTH; ++x) {
        const uint32_t green = (47U * x + 13U) % 198U;
        blue += (changes[x] == '2') ? 1U : (changes[x] == '1') ? 255U : 0U;
        rgb[x][0] = rgb[x][1] = (uint8_t)green;
        rgb[x][2] = (uint8_t)(green + blue);
    }
    const tit_view v = {.pixels = rgb[0], .stride = sizeof rgb, .width = WIDTH, .height = 1U, .bytes = 3U};
    const tit_pixels p = {.view = &v, .width = WIDTH, .height = 1U};
    check_rgba(one, many, &p);
}

/*
 * A calm sheet with a few extreme pixels that lead the weighted guess so far off that a number is too large to be
 * written. In a large sheet they lie between the rows that the plan is made from, so that all has to be planned again.
 */
static void check_surprise(tit_pool *one, tit_pool *many, uint32_t width, uint32_t height, uint32_t left) {
    static const char signs[3][5] = {"  -+", "-- +", " +- "}; /* of green; blue has the other one */
    uint32_t *cells = malloc((size_t)width * height * sizeof *cells);
    const uint32_t **rows = malloc(height * sizeof *rows);
    CHECK(cells != NULL && rows != NULL);
    uint32_t random = 5U;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *row = cells + (size_t)y * width;
        rows[y] = row;
        for (uint32_t x = 0; x < width; ++x) {
            const bool is_near = y < 16U && x + 1U >= left && x < left + 16U;
            const uint32_t green = is_near ? 0U : 40U + (next_random(&random) >> 9U & 7U);
            row[x] = green * (1U | 1U << 9U | 1U << 18U);
        }
        for (uint32_t x = 0; y >= 1U && y < 4U && x < 4U; ++x) {
            const char sign = signs[y - 1U][x];
            const uint32_t high = 255U;
            const uint32_t low = 512U - 255U;
            row[left + 3U + x] = (sign == '+') ? high << 9U | low << 18U : (sign == '-') ? low << 9U | high << 18U : 0U;
        }
    }
    const tit_pixels p = {.cells = rows, .width = width, .height = height, .pace = TIT_PHOTO_UNHURRIED};
    tit_photo plain;
    tit_photo fast;
    CHECK(tit_photo_code_plainly(&plain, one, &p, TIT_MIN_GROUP_DIM));
    CHECK(tit_photo_code(&fast, many, &p, TIT_MIN_GROUP_DIM));
    CHECK(is_same(&plain, &fast));
    check_reading(&plain, &p, TIT_MIN_GROUP_DIM);
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    free(rows);
    free(cells);
}

/* Pictures that a plan for pairs made from some of their rows thinks too well of. */
typedef enum trap {
    TRAP_ZIGZAG, /* no group has a pair of zeros, so each has to list whole numbers */
    TRAP_BANDS, /* two kinds of groups take turns */
    TRAP_STRIP, /* the lists of all groups take more room than their pixels */
    TRAP_LATE_NOISE, /* rows that are not looked at need a longer list */
    TRAP_FOOT, /* low groups below high ones are of another kind, but matter little */
} trap;

static uint32_t draw_trap(trap kind, uint32_t x, uint32_t y, uint32_t *random) {
    const bool is_calm = kind == TRAP_FOOT && y < 256U;
    const uint32_t dots = next_random(random) >> 7U;
    const uint32_t green = is_calm ? 60U + x / 8U + dots % 4U : 16U + dots % 224U;
    const uint32_t noise = next_random(random) >> 7U;
    uint32_t red = green + noise % 7U - 3U;
    uint32_t blue = green + noise / 7U % 7U - 3U;
    if (is_calm) {
        red = green + noise % 2U;
        blue = green + noise / 8U % 2U;
    } else if (kind == TRAP_ZIGZAG || kind == TRAP_FOOT) {
        red = green + (((x ^ y) & 1U) != 0U ? 1U : UINT32_MAX);
    } else if (kind == TRAP_BANDS && (x / TIT_MAX_GROUP_DIM) % 2U != 0U) {
        red = green + 11U;
        blue = green - 9U;
    } else if (kind == TRAP_LATE_NOISE && y % 5U == 1U && y < 16U && x < 256U) {
        red = noise & 255U;
        blue = noise >> 8U & 255U;
    }
    return red | green << 8U | blue << 16U;
}

static size_t size_of(const tit_photo *photo) {
    size_t size = photo->shared.size;
    for (uint32_t i = 0; i < photo->group_count; ++i) {
        size += photo->groups[i].size;
    }
    return size;
}

static void check_trap(tit_pool *pool, trap kind, uint32_t width, uint32_t height, uint32_t group_dim) {
    enum { SHARE = 25 };
    uint8_t *rgba = malloc((size_t)width * height * 4U);
    CHECK(rgba != NULL);
    uint32_t random = 11U;
    for (size_t i = 0; i < (size_t)width * height; ++i) {
        const uint32_t pixel = draw_trap(kind, (uint32_t)(i % width), (uint32_t)(i / width), &random);
        memcpy(rgba + i * 4U, &pixel, sizeof pixel);
    }
    const tit_view v = {.pixels = rgba, .stride = (size_t)width * 4U, .width = width, .height = height, .bytes = 4U};
    const tit_pixels p = {.view = &v, .width = width, .height = height};
    tit_photo chosen;
    tit_photo quick;
    CHECK(tit_photo_code(&chosen, pool, &p, group_dim));
    CHECK(tit_photo_code_quickly(&quick, pool, &p, group_dim, !tit_cpu_has_vectors()));
    CHECK(size_of(&chosen) <= size_of(&quick) + size_of(&quick) / SHARE);
    check_reading(&chosen, &p, group_dim);
    tit_photo_release(&chosen);
    tit_photo_release(&quick);
    free(rgba);
}

/* Half noise and half calm, in columns of so many pixels, as the quick way writes it. */
static size_t size_of_columns(tit_pool *pool, uint8_t *rgba, uint32_t columns) {
    enum { WIDTH = 2048, HEIGHT = 512 };
    uint32_t random = 5U;
    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
        const uint32_t noise = next_random(&random);
        const uint32_t calm = 100U + i % WIDTH / 32U + (noise >> 9U & 3U);
        const uint32_t pixel = (i % WIDTH / columns % 2U != 0U) ? noise : calm | calm << 8U | calm << 16U;
        memcpy(rgba + (size_t)i * 4U, &pixel, sizeof pixel);
    }
    const tit_view v = {.pixels = rgba, .stride = WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .bytes = 4U};
    const tit_pixels p = {.view = &v, .width = WIDTH, .height = HEIGHT};
    tit_photo photo;
    CHECK(tit_photo_code_quickly(&photo, pool, &p, TIT_MIN_GROUP_DIM, !tit_cpu_has_vectors()));
    const size_t size = size_of(&photo);
    tit_photo_release(&photo);
    return size;
}

/* What is sampled to choose the codes must not miss a kind of groups that comes at even distances. */
static void check_columns(tit_pool *pool, uint8_t *rgba) {
    enum { SHARE = 20 };
    const size_t even = size_of_columns(pool, rgba, TIT_MIN_GROUP_DIM);
    const size_t halves = size_of_columns(pool, rgba, 8U * TIT_MIN_GROUP_DIM);
    CHECK(even <= halves + halves / SHARE);
}

/* Icons of soft discs, each of its own colour, on a ground that is the same as before. Some cells are negative. */
static uint32_t icon_at(uint32_t x, uint32_t y, bool is_signed) {
    const uint32_t icon = x / 40U + y / 40U * 5U;
    const int32_t dx = (int32_t)(x % 40U) - 12;
    const int32_t dy = (int32_t)(y % 40U) - 10;
    const int32_t height = 80 - dx * dx - dy * dy;
    if (height <= 0) {
        return 0U;
    }
    const int32_t red = height * 2 + (int32_t)(icon % 7U) * 9;
    const int32_t green = 255 - height - (int32_t)(icon % 5U) * 20;
    const int32_t blue = is_signed ? -3 * height : (int32_t)(icon * 31U % 200U);
    return ((uint32_t)red & 511U) | ((uint32_t)green & 511U) << 9U | ((uint32_t)blue & 511U) << 18U;
}

/* Sheets with a tree that is learned from them. */
static void check_icons(tit_pool *one, tit_pool *many, uint32_t width, uint32_t height, uint32_t kind) {
    uint32_t *cells = malloc((size_t)width * height * sizeof *cells);
    const uint32_t **rows = malloc(height * sizeof *rows);
    CHECK(cells != NULL && rows != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        rows[y] = cells + (size_t)y * width;
        for (uint32_t x = 0; x < width; ++x) {
            cells[(size_t)y * width + x] = icon_at(x, y, (kind & 1U) != 0U);
        }
    }
    const tit_pixels p = {.cells = rows, .width = width, .height = height, .has_alpha = (kind & 2U) != 0U};
    const uint32_t group_dim = ((kind & 4U) != 0U) ? 256U : 128U;
    tit_photo plain;
    tit_photo fast;
    tit_photo shared_out;
    tit_photo usual;
    bool fits[3];
    CHECK(tit_learned_groups_code_plainly(&plain, one, &p, group_dim, &fits[0]));
    CHECK(tit_learned_groups_code(&fast, one, &p, group_dim, &fits[1]));
    CHECK(tit_learned_groups_code(&shared_out, many, &p, group_dim, &fits[2]));
    CHECK(fits[0] && fits[1] && fits[2] && is_same(&plain, &fast) && is_same(&plain, &shared_out));
    check_reading(&plain, &p, group_dim);
    CHECK(tit_photo_code(&usual, many, &p, group_dim));
    CHECK(width * height < 10000U || size_of(&plain) * 10U < size_of(&usual) * 9U);
    tit_photo_release(&plain);
    tit_photo_release(&fast);
    tit_photo_release(&shared_out);
    tit_photo_release(&usual);
    free(rows);
    free(cells);
}

/* Only sheets that are often repeated, and neither too narrow nor too low for that, get a tree of their own. */
static void check_others(tit_pool *pool) {
    enum { SIDE = 64 };
    uint32_t cells[SIDE][SIDE];
    const uint32_t *rows[SIDE];
    uint32_t random = 9U;
    for (uint32_t y = 0; y < SIDE; ++y) {
        rows[y] = cells[y];
        for (uint32_t x = 0; x < SIDE; ++x) {
            cells[y][x] = next_random(&random) & 0xFF01FEU;
        }
    }
    static const uint32_t sizes[][2] = {{SIDE, SIDE}, {15, SIDE}, {SIDE, 1}};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        const tit_pixels p = {.cells = rows, .width = sizes[i][0], .height = sizes[i][1]};
        tit_photo photo;
        bool fits = true;
        CHECK(tit_learned_groups_code(&photo, pool, &p, TIT_MIN_GROUP_DIM, &fits) && !fits);
    }
}

static void check_all_icons(tit_pool *one, tit_pool *many, uint32_t step) {
    static const uint32_t sizes[][2] = {{16, 2}, {17, 40}, {128, 128}, {129, 127}, {300, 200}, {1000, 90}, {256, 257}};
    for (uint32_t i = 0; i < sizeof sizes / sizeof *sizes * 8U; i += step) {
        check_icons(one, many, sizes[i / 8U][0], sizes[i / 8U][1], i % 8U);
    }
    check_others(one);
}

static void draw_all(tit_view *v, uint8_t *rgba, drawing kind, uint32_t *random) {
    for (size_t k = 0; k < (size_t)v->width * v->height * 4U; ++k) {
        const uint32_t pixel = (uint32_t)(k / 4U);
        rgba[k] = draw(kind, pixel % v->width, pixel / v->width, (uint32_t)(k % 4U), random);
    }
    v->pixels = rgba;
    v->stride = (size_t)v->width * 4U;
}

/* Readers open no frame with too many groups, which narrow pictures reach first. */
static void check_groups(void) {
    static const uint32_t sizes[][3] = {{8000U, 8000U, 128U}, {7456257U, 4U, 256U}, {4U, 7456257U, 256U}};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        const tit_pixels pixels = {.width = sizes[i][0], .height = sizes[i][1], .pace = TIT_PHOTO_UNHURRIED};
        const uint32_t dim = tit_photo_group_dim(&pixels);
        CHECK(dim == sizes[i][2] && tit_section_count(pixels.width, pixels.height, dim) <= TIT_MAX_SECTIONS);
    }
}

/* Any step but 1 leaves out the largest pictures too. */
int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_groups();
    static const uint32_t sizes[][2] = {
        {1U, 1U},   {1U, 40U},  {40U, 1U},    {2U, 2U},     {3U, 17U},  {17U, 3U},    {15U, 9U},    {16U, 8U},
        {33U, 10U}, {64U, 64U}, {127U, 129U}, {128U, 128U}, {129U, 7U}, {130U, 145U}, {257U, 131U},
    };
    enum { LARGE_WIDTH = 1030, LARGE_HEIGHT = 1030 }; /* too large to be looked at whole before it is written */
    uint8_t *rgba = malloc((size_t)LARGE_WIDTH * LARGE_HEIGHT * 4U);
    tit_pool *one = tit_pool_open(1U, 1U, NULL);
    tit_pool *many = tit_pool_open(3U, 3U, NULL);
    CHECK(rgba != NULL && one != NULL && many != NULL);
    uint32_t random = 7U;
    for (uint32_t i = 0; i < sizeof sizes / sizeof *sizes * DRAWINGS; i += step) {
        tit_view v = {.width = sizes[i / DRAWINGS][0], .height = sizes[i / DRAWINGS][1], .bytes = 4U};
        tit_pixels p = {.view = &v, .width = v.width, .height = v.height};
        draw_all(&v, rgba, (drawing)(i % DRAWINGS), &random);
        check_rgba(one, many, &p);
        p.has_alpha = true;
        check_rgba(one, many, &p);
    }
    static const drawing large[] = {DRAW_EXTREME_NOISE, DRAW_PATCHWORK};
    for (uint32_t i = 0; i < sizeof large / sizeof *large && step == 1U; ++i) {
        tit_view v = {.width = LARGE_WIDTH, .height = LARGE_HEIGHT, .bytes = 4U};
        const tit_pixels p = {
            .view = &v, .width = v.width, .height = v.height, .has_alpha = i == 0U, .pace = TIT_PHOTO_UNHURRIED};
        draw_all(&v, rgba, large[i], &random);
        check_rgba(one, many, &p);
    }
    for (uint32_t kind = 0; kind < DRAWINGS; kind += step) { /* just too large for the weighted guess */
        tit_view v = {.width = 743U, .height = 353U, .bytes = 4U};
        const tit_pixels p = {.view = &v, .width = v.width, .height = v.height};
        draw_all(&v, rgba, (drawing)kind, &random);
        check_rgba(one, many, &p);
    }
    check_surprise(one, many, 300U, 128U, 0U);
    check_signed_cells(one, many, 300U, 270U, 31U);
    check_signed_cells(one, many, 300U, 60U, 511U);
    check_all_icons(one, many, step);
    if (step == 1U) {
        check_surprise(one, many, LARGE_WIDTH, LARGE_HEIGHT, 2U * TIT_MIN_GROUP_DIM);
        check_trap(many, TRAP_STRIP, 1U, 262145U, 256U);
        check_long_numbers(one, many);
    }
    check_highest_state(one, many);
    check_columns(many, rgba);
    check_trap(many, TRAP_ZIGZAG, 513U, 513U, TIT_MAX_GROUP_DIM);
    check_trap(many, TRAP_BANDS, 2048U, 512U, TIT_MAX_GROUP_DIM);
    check_trap(many, TRAP_LATE_NOISE, 600U, 600U, TIT_MAX_GROUP_DIM);
    check_trap(many, TRAP_FOOT, 1024U, 288U, 256U);
    tit_pool_close(many);
    tit_pool_close(one);
    free(rgba);
    CHECK(light_channels > 0U && weighed_channels > 0U);
    return 0;
}
