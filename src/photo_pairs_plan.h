#ifndef TIT_PHOTO_PAIRS_PLAN_H
#define TIT_PHOTO_PAIRS_PLAN_H

#include "pair_order.h"
#include "photo_plan.h"

/* The codes of photo_pairs.h, all of them prefix codes. */
enum {
    TIT_CHIEF_TOKENS = 16, /* of what the first channel is off its gradient, below 1 << TIT_PHOTO_NUMBER_BITS */
    TIT_CHIEF_COMMON = 1 << 10, /* numbers below this have at most 9 raw bits */
    TIT_CHIEF_CODE_BITS = 9, /* at most, so that readers get by with small tables */
    TIT_PAIR_CODE_BITS = 10,
    TIT_STEP_FIRST_LENGTH = 512, /* the token of the shortest copy in a palette, above those of all numbers */
    TIT_STEP_TOKENS = TIT_STEP_FIRST_LENGTH + 16,
    TIT_WORD_SHIFT = 24, /* of the number of bits in a word, which stand below it with the first one lowest */
    TIT_PAIR_FAR = TIT_PAIR_LEVELS << TIT_PAIR_PLACE_BITS, /* where the table of pairs has a word for all others */
};

#define TIT_WORD_RARE (UINT32_C(1) << 31U) /* marks a word that cannot be put as fast as others; alone, that is none */

typedef struct tit_pair_counts {
    uint32_t chief[TIT_PAIR_LEVELS][TIT_CHIEF_TOKENS];
    uint32_t pairs[TIT_PAIR_LEVELS][TIT_PAIR_TOKENS];
} tit_pair_counts;

extern const tit_uint_config tit_chief_config;
extern const tit_uint_config tit_pair_config; /* which gives a cell of the order a token */

typedef struct tit_pair_plan {
    uint32_t chief[TIT_PAIR_LEVELS << TIT_PHOTO_NUMBER_BITS]; /* the word for each number */
    uint32_t pairs[TIT_PAIR_FAR + 1]; /* for each level above the place of a pair */
    uint32_t others[TIT_PAIR_LEVELS][TIT_PAIR_OTHER_CELLS]; /* less their raw bits */
    tit_bits tables; /* the tree and all codes */
    tit_bits order[2]; /* the rows of a palette as far as they are the same in each group */
    tit_prefix_code steps[2][TIT_STEP_TOKENS]; /* of the numbers behind that */
    tit_prefix_code distance; /* of the number before, with nothing behind it */
    uint32_t other_pairs; /* that a group may list */
    uint64_t cost; /* of what was counted, in bits, with a guess at the lists of other pairs */
} tit_pair_plan;

/* The place of a pair in a table of them, by both differences. */
static inline uint32_t tit_pair_place(int32_t first, int32_t second) {
    const uint32_t half = TIT_PAIR_SIDE / 2;
    return ((uint32_t)first + half) << TIT_PAIR_BITS | ((uint32_t)second + half);
}

/* Many other pairs get as many cells as there are for them, few of them as good as all. Null when memory runs out. */
tit_pair_plan *tit_pair_plan_open(const tit_pair_counts *counts, bool has_many);
void tit_pair_plan_close(tit_pair_plan *plan);

/* Appends a number of one of the rows behind the order: what it is more than the one before it. */
void tit_pair_put_step(tit_bits *out, const tit_pair_plan *plan, uint32_t row, int32_t step);

/* Appends numbers that are the same as the last one. */
void tit_pair_put_rest(tit_bits *out, const tit_pair_plan *plan, uint32_t row, uint32_t count);

#endif
