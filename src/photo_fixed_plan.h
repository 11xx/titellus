#ifndef TIT_PHOTO_FIXED_PLAN_H
#define TIT_PHOTO_FIXED_PLAN_H

#include "photo_fixed.h"
#include "photo_plan.h"

/* Prefix codes for photo_fixed.h, one for each level of each channel. */
enum {
    TIT_FIXED_NUMBER_TOKENS = 16, /* of numbers below 1 << TIT_PHOTO_NUMBER_BITS */

    /*
     * No code of a number is shorter than a bit here, so stretches of zeros are copies of the zero before them, which
     * is written first if there is none. They begin where so many zeros start at a multiple of as many in a row.
     */
    TIT_FIXED_RUN = 8,
    TIT_FIXED_LEAST_COPY = TIT_FIXED_RUN - 1,
    TIT_FIXED_COPY_TOKENS = 21, /* one for each number of bits that a length has beyond the least one */
    TIT_FIXED_SYMBOLS = TIT_FIXED_NUMBER_TOKENS + TIT_FIXED_COPY_TOKENS,

    TIT_FIXED_RARE = 1 << 7, /* stands for the length of a code that is not in the short tables */
};

/* The token of a copy among those of copies: 0 for the shortest, and one more than its raw bits for any other. */
static inline uint32_t tit_fixed_copy_token(uint32_t length) {
    return (length == TIT_FIXED_LEAST_COPY) ? 0U : 32U - (uint32_t)__builtin_clz(length - TIT_FIXED_LEAST_COPY);
}

/* Tokens of numbers, then those of copies, on each level. */
typedef uint32_t tit_fixed_counts[TIT_FIXED_LEVELS][TIT_FIXED_SYMBOLS];

typedef struct tit_fixed_channel {
    tit_fixed_counts freq;
    tit_prefix_code prefix[TIT_FIXED_LEVELS][TIT_FIXED_SYMBOLS];

    /* Of tokens whose codes fill a byte at most, and leave a bit of it when raw bits follow. */
    uint8_t lengths[TIT_FIXED_LEVELS][TIT_FIXED_NUMBER_TOKENS];
    uint8_t codes[TIT_FIXED_LEVELS][TIT_FIXED_NUMBER_TOKENS];
} tit_fixed_channel;

extern const tit_uint_config tit_fixed_config; /* of numbers */

/* Counts what a row would be written as, but for copies that reach beyond it. */
void tit_fixed_count(tit_fixed_counts counts, const tit_fixed_row *row, uint32_t width);

/* Makes the codes of a channel from what was counted in some of its rows, all in all at least one number. */
void tit_fixed_make_codes(tit_fixed_channel *plan, tit_fixed_counts counts, tit_code_scratch *scratch);

/* Appends the tree of all channels and their codes. */
bool tit_fixed_put_plan(tit_bits *out, const tit_fixed_channel *channels, uint32_t count);

#endif
