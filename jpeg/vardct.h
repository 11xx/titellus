#ifndef TIJ_VARDCT_H
#define TIJ_VARDCT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "entropy.h"
#include "jpeg_data.h"

/*
 * What reading and writing share of the frames that hold the coefficients of a JPEG: blocks of 8 by 8 alone. The format
 * knows three channels: blue chroma or red, luma or green, red chroma or blue. Grey pictures only use the second.
 */
enum {
    TIJ_CHANNELS = 3,
    TIJ_GROUP_BLOCKS = 32, /* along the side of a group */
    TIJ_LOW_GROUP_BLOCKS = 256, /* and of a group of the lowest frequencies */
    TIJ_TILE_BLOCKS = 8, /* of blocks that share how chroma follows from luma */
    TIJ_BLOCK_KINDS = 13, /* sizes of blocks; those of 8 by 8 are the first one */
    TIJ_BLOCK_CONTEXTS = 16, /* at most */
    TIJ_LOW_CONTEXTS = 64, /* what the lowest frequencies tell about a block, at most */
    TIJ_COUNT_CONTEXTS = 37, /* for how many coefficients a block has, by what those around it have */
    TIJ_VALUE_CONTEXTS = 458, /* for a coefficient, by its place and by how many are still to come */
    TIJ_CONTEXTS = TIJ_COUNT_CONTEXTS + TIJ_VALUE_CONTEXTS, /* for each context of a block */
    TIJ_FIRST_GUESS = 32, /* of the number of coefficients of the first block */
    TIJ_SCALE_ONE = 65536, /* the scale of all quantisation that changes nothing */
    TIJ_FACTOR_BITS = 11, /* of the fraction of a factor from luma to chroma */
    TIJ_FACTOR_UNITS = 84, /* that make a factor of 1 */
};

/* The bits of a number in 16 bits that stands for 1 / 2040: a quantum of 1 in a JPEG, of a sample from 0 to 1. */
enum { TIJ_QUANT_UNIT = 0x1004 };

static const uint8_t tij_channel_order[TIJ_CHANNELS] = {1, 0, 2}; /* in which the channels of a block come */

/* The component that a channel holds; that of a grey picture stands for all. */
static inline uint32_t tij_component_of(uint32_t channel, uint32_t components, bool is_rgb) {
    static const uint8_t turned[TIJ_CHANNELS] = {1, 0, 2};
    return (components == 1U) ? 0U : is_rgb ? channel : turned[channel];
}

/* The place in zigzag order of a JPEG that comes at this place by the order of JPEG XL. */
extern const uint8_t tij_natural_order[TIJ_COEFFICIENTS];

/* Parts of the contexts of coefficients. */
extern const uint8_t tij_place_context[TIJ_COEFFICIENTS];
extern const uint8_t tij_left_context[TIJ_COEFFICIENTS];

static inline uint32_t tij_count_context(uint32_t guess) {
    return (guess < 8U) ? guess : 4U + guess / 2U;
}

/* left is how many coefficients are still to come, with this one, and k its place. */
static inline uint32_t tij_value_context(uint32_t left, uint32_t k, uint32_t before_is_set) {
    return ((uint32_t)tij_left_context[left] + tij_place_context[k]) * 2U + before_is_set;
}

/* What the counts of the blocks above and to the left say about the count of this one. Null has none above. */
static inline uint32_t tij_guess_count(const uint8_t *above, const uint8_t *here, uint32_t x) {
    if (x == 0U) {
        return (above == NULL) ? TIJ_FIRST_GUESS : above[0];
    }
    return (above == NULL) ? here[x - 1U] : ((uint32_t)above[x] + here[x - 1U] + 1U) / 2U;
}

/* How often the rows and columns of a channel are halved. */
typedef struct tij_shifts {
    uint8_t x[TIJ_CHANNELS];
    uint8_t y[TIJ_CHANNELS];
} tij_shifts;

/* Thresholds of the lowest frequency for each channel, and the context of each block. */
typedef struct tij_block_contexts {
    int32_t thresholds[TIJ_CHANNELS][15];
    uint32_t threshold_count[TIJ_CHANNELS];
    uint32_t count; /* of contexts */
    uint32_t low_contexts; /* those that the thresholds make */
    uint8_t of[TIJ_CHANNELS][TIJ_LOW_CONTEXTS];
} tij_block_contexts;

/* Which of its low contexts a block has, from the DC of the three channels at its place. */
static inline uint32_t tij_low_context(const tij_block_contexts *b, const int32_t dc[TIJ_CHANNELS]) {
    static const uint8_t order[TIJ_CHANNELS] = {0, 2, 1};
    uint32_t context = 0;
    for (uint32_t i = 0; i < TIJ_CHANNELS; ++i) {
        const uint32_t c = order[i];
        uint32_t above = 0;
        for (uint32_t k = 0; k < b->threshold_count[c]; ++k) {
            above += (dc[c] > b->thresholds[c][k]) ? 1U : 0U;
        }
        context = context * (b->threshold_count[c] + 1U) + above;
    }
    return context;
}

/* Integer fields of the format. */
extern const tit_u32 tij_scale_field;
extern const tit_u32 tij_low_scale_field;
extern const tit_u32 tij_threshold_field;
extern const tit_u32 tij_orders_field;

static inline uint32_t tij_ceil_log2(uint32_t v) {
    return (v <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(v - 1U);
}

#endif
