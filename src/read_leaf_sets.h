#ifndef TIT_READ_LEAF_SETS_H
#define TIT_READ_LEAF_SETS_H

#include "read_tree.h"

/*
 * A tree without its questions. Each question is about one of a few values, and each level of such a value, between
 * two limits, allows a set of leaves. All values together allow a single one, whatever the order of the questions, so
 * finding it takes a look for each value and no way through the tree. What the row above says about a sample can be
 * put together before its row is read, and then only what the sample to the left decides is still open.
 */
enum {
    TIT_SET_MOST_WORDS = 16,
    TIT_SET_LEAVES = 64 * TIT_SET_MOST_WORDS,
    TIT_SET_SAMPLE = 1024, /* no sample may be larger, without its sign, */
    TIT_SET_REACH = 4 * TIT_SET_SAMPLE, /* which keeps all that questions ask for within this */
    TIT_SET_VALUES = 2 * TIT_SET_REACH + 1,
    TIT_SET_BEFORE = 3, /* earlier channels that questions may reach back to */
};

/* The values that questions are about, once the sizes of samples are told by their values too. */
typedef enum tit_set_axis {
    TIT_SET_LEFT = 0, /* the first five wait for the sample to the left */
    TIT_SET_OUTER_SLOPE,
    TIT_SET_GRADIENT,
    TIT_SET_LEFT_SLOPE,
    TIT_SET_LEFT_LESS_GUESS,
    TIT_SET_WEIGHTED_ERROR, /* kept within the reach */
    TIT_SET_UP,
    TIT_SET_UPPER_SLOPE,
    TIT_SET_UP_SLOPE,
    TIT_SET_RIGHT_SLOPE,
    TIT_SET_BEFORE_VALUES, /* value and miss of the gradient, for each earlier channel */
    TIT_SET_AXES = TIT_SET_BEFORE_VALUES + 2 * TIT_SET_BEFORE,
} tit_set_axis;

/* Values that share a table, with a set for each pair of their levels. */
typedef enum tit_set_pair {
    TIT_PAIR_LEFT = 0, /* left, and outer slope */
    TIT_PAIR_GRADIENT, /* gradient, and left slope */
    TIT_PAIR_MISS, /* left less guess, and weighted error */
    TIT_PAIR_UP, /* up, and upper slope */
    TIT_PAIR_SLOPES, /* up slope, and right slope */
    TIT_PAIR_BEFORE, /* value and miss of the gradient, one pair for each earlier channel */
    TIT_SET_PAIRS = TIT_PAIR_BEFORE + TIT_SET_BEFORE,
} tit_set_pair;

typedef struct tit_leaf_answer {
    uint32_t first; /* where the slots of its code start */
    int32_t offset;
    uint32_t predictor;
    uint32_t code;
} tit_leaf_answer;

/* Rows or columns for which the same set holds. */
typedef struct tit_set_stretch {
    uint32_t last; /* of them */
    uint32_t place; /* of the set */
} tit_set_stretch;

/* All tables lie one behind the other, so that a loop needs a single pointer for them. */
typedef struct tit_leaf_sets {
    uint32_t words; /* of 64 bits in a set: 1, or a multiple of 4 */
    uint32_t predictors; /* a bit for each one */
    uint32_t earlier; /* channels that are asked about and there */
    uint32_t asked; /* a bit for each pair that decides anything */
    tit_set_stretch *rows;
    tit_set_stretch *columns; /* or null when nothing asks for them */
    tit_leaf_answer answers[TIT_SET_LEAVES];
    /* For each value, from -TIT_SET_REACH on, a number of words. Those of a pair together lead to its set. */
    uint16_t levels[TIT_SET_AXES][TIT_SET_VALUES];
    uint64_t *sets;
    uint64_t room[];
} tit_leaf_sets;

/* sets stays null when the tree has too many leaves, or asks for something else. earlier channels are there. */
titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_read_tree *tree, uint32_t earlier, uint32_t log_alphabet,
                                   tit_leaf_sets **sets);
void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets);

#endif
