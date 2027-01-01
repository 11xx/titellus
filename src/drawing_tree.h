#ifndef TIT_DRAWING_TREE_H
#define TIT_DRAWING_TREE_H

#include "numbers.h"
#include "pool.h"

/*
 * The tree that gives the pixels of a drawing their contexts. It is grown from what was counted in boxes, each of which
 * stands for pixels whose neighbours are alike in the same way and have places on the same levels.
 */
enum {
    TIT_BOX_KIND_BITS = 3,
    TIT_BOX_KINDS = 1 << TIT_BOX_KIND_BITS, /* which of the neighbours are alike, a bit for each question */
    TIT_BOX_LEVELS = 8, /* of a place in the palette, cut at the limits below */
    TIT_BOXES = TIT_BOX_KINDS * TIT_BOX_LEVELS * TIT_BOX_LEVELS, /* a kind, the level to the left and that above */
    TIT_BOX_TOKENS = 64, /* that are told apart; the rest count as the last */
    TIT_DRAWING_LEAVES = 160, /* at most */
    TIT_DRAWING_REPEATS = 1 << TIT_BOX_KIND_BITS, /* at most, of one leaf in the tree as it is written */
};

/* A place is on the level that says how many of these it is greater than. The classes of the palette end at some. */
enum {
    TIT_LIMIT_0 = 0,
    TIT_LIMIT_1 = 1,
    TIT_LIMIT_2 = 3,
    TIT_LIMIT_3 = 7,
    TIT_LIMIT_4 = 15,
    TIT_LIMIT_5 = 127,
    TIT_LIMIT_6 = 1023
};
static const int32_t tit_level_limits[TIT_BOX_LEVELS - 1] = {TIT_LIMIT_0, TIT_LIMIT_1, TIT_LIMIT_2, TIT_LIMIT_3,
                                                             TIT_LIMIT_4, TIT_LIMIT_5, TIT_LIMIT_6};

/* The tokens of some pixels with each guess of tit_guess_tokens. */
typedef struct tit_guess_counts {
    uint32_t of[TIT_GUESSES][TIT_BOX_TOKENS];
} tit_guess_counts;

typedef struct tit_box_sums {
    tit_guess_counts boxes[TIT_BOXES];
} tit_box_sums;

typedef struct tit_drawing_leaves {
    uint32_t count;
    float bits; /* of all counted numbers */
    uint32_t counted;
    uint8_t leaf_of[TIT_BOXES];
    uint8_t predictors[TIT_DRAWING_LEAVES];
    tit_token_costs costs[TIT_DRAWING_LEAVES];
} tit_drawing_leaves;

/*
 * Adds up all sums in the first one and adds the tree for it to another tree, whose leaves get the contexts from this
 * one on. root is where it begins. As it is written it has at most so many leaves, which are no fewer than
 * TIT_DRAWING_REPEATS. False when memory runs out.
 */
bool tit_grow_drawing_tree(tit_tree *tree, tit_drawing_leaves *leaves, uint16_t *root, tit_pool *pool,
                           tit_box_sums *sums, uint32_t sum_count, uint32_t context, uint32_t most);

#endif
