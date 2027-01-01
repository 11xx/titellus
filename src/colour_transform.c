#include "colour_transform.h"

#include <string.h>

#include "memory.h"
#include "symbols.h"

enum {
    COLOUR_KINDS = 7,
    LUMA = 6, /* the kind with a light channel and two of colour */
};

/* The transforms of the format that are tried: the remainder by COLOUR_KINDS says how, the rest which is first. */
static const uint8_t tried_types[] = {0, 2, 3, 5, 6, 8, 10, 17, 27};

/* The way in which numbers are priced, of which 65,535 is the largest. */
static const tit_uint_config price_config = {.split = 4, .msb = 1, .lsb = 0};
enum {
    PRICED_TOKENS = 48,
    PRICED_PIXELS = 1 << 11, /* of a picture, about, to choose its transform */
};

static uint32_t extra_bits(uint32_t token) {
    const uint32_t whole = 1U << price_config.split;
    return (token < whole) ? 0U : price_config.split - 1U + (token - whole) / 2U;
}

static inline int32_t channel_of(uint32_t pixel, uint32_t channel, bool is_cell) {
    return is_cell ? (int32_t)((pixel >> (9U * channel) & 0x1FFU) ^ 0x100U) - 0x100
                   : (int32_t)(pixel >> (8U * channel) & 0xFFU);
}

static inline __attribute__((always_inline)) void transform(const uint32_t *pixels, uint32_t count, uint32_t type,
                                                            bool is_cell, int16_t *const planes[3]) {
    const uint32_t kind = type % COLOUR_KINDS;
    const uint32_t order = type / COLOUR_KINDS;
    const uint32_t second = (order + 1U + order / 3U) % 3U;
    const uint32_t third = (order + 2U - order / 3U) % 3U;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t a = channel_of(pixels[i], order % 3U, is_cell);
        const int32_t b = channel_of(pixels[i], second, is_cell);
        const int32_t c = channel_of(pixels[i], third, is_cell);
        int32_t out[3] = {a, b, ((kind & 1U) != 0U) ? c - a : c};
        if (kind == LUMA) {
            out[1] = a - c;
            const int32_t middle = c + (out[1] >> 1);
            out[2] = b - middle;
            out[0] = middle + (out[2] >> 1);
        } else if (kind >= 4U) {
            out[1] = b - ((a + c) >> 1);
        } else if (kind >= 2U) {
            out[1] = b - a;
        }
        for (uint32_t k = 0; k < 3U; ++k) {
            planes[k][i] = (int16_t)out[k];
        }
    }
}

void tit_transform_colours(const uint32_t *pixels, uint32_t count, uint32_t type, bool are_cells,
                           int16_t *const planes[3]) {
    if (are_cells) {
        transform(pixels, count, type, true, planes);
    } else {
        transform(pixels, count, type, false, planes);
    }
}

static int32_t clamped_gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    return (up_left >= high) ? low : (up_left <= low) ? high : left + up - up_left;
}

static void count_off(uint32_t counts[PRICED_TOKENS], int32_t off) {
    counts[tit_tokenize(price_config, tit_pack_signed(off)).token] += 1U;
}

float tit_price_plane(const int16_t *samples, uint32_t width, uint32_t height, uint32_t step) {
    enum { THIN = 2 /* rows or columns, of which the first is too large a part to leave out */ };
    uint32_t counts[PRICED_TOKENS] = {0};
    if (step == 1U && (width <= THIN || height <= THIN)) {
        for (uint32_t x = 1; x < width; ++x) {
            count_off(counts, samples[x] - samples[x - 1U]);
        }
        for (uint32_t y = 1; y < height; ++y) {
            count_off(counts, samples[(size_t)y * width] - samples[(size_t)(y - 1U) * width]);
        }
    }
    for (uint32_t y = 1; y < height; y += step) {
        const int16_t *row = samples + (size_t)y * width;
        const int16_t *up = row - width;
        for (uint32_t x = 1; x < width; ++x) {
            count_off(counts, row[x] - clamped_gradient(row[x - 1U], up[x], up[x - 1U]));
        }
    }
    float bits = tit_counts_cost(counts, PRICED_TOKENS);
    for (uint32_t t = 1U << price_config.split; t < PRICED_TOKENS; ++t) {
        bits += (float)(counts[t] * extra_bits(t));
    }
    return bits;
}

bool tit_choose_transform(const uint32_t *pixels, uint32_t width, uint32_t height, int16_t *const planes[3],
                          uint32_t *type, float *bits) {
    const uint32_t step = width * height / PRICED_PIXELS;
    const bool is_part = step >= 3U && height >= 2U * step;
    const uint32_t rows = is_part ? height / step * 2U : height; /* in pairs, if a part is enough */
    const uint32_t *from = pixels;
    uint32_t *some = is_part ? tit_new((size_t)rows * width * sizeof *some) : NULL;
    if (is_part && some == NULL) {
        return false;
    }
    for (uint32_t y = 0; is_part && y < rows; y += 2U) {
        memcpy(some + (size_t)y * width, pixels + (size_t)(y / 2U * step + step / 2U) * width,
               2U * width * sizeof *some);
        from = some;
    }
    for (uint32_t i = 0; i < sizeof tried_types; ++i) {
        float sum = 0.0F;
        tit_transform_colours(from, width * rows, tried_types[i], false, planes);
        for (uint32_t k = 0; k < 3U; ++k) {
            sum += tit_price_plane(planes[k], width, rows, is_part ? 2U : 1U);
        }
        if (i == 0U || sum < *bits) {
            *bits = sum;
            *type = tried_types[i];
        }
    }
    *bits *= is_part ? (float)step : 1.0F;
    tit_drop(some);
    return true;
}
