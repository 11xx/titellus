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
    TIT_SET_WORDS = 4,
    TIT_SET_LEAVES = 64 * TIT_SET_WORDS,
    TIT_SET_SAMPLE = 1024, /* no sample may be larger, without its sign, */
    TIT_SET_REACH = 4 * TIT_SET_SAMPLE, /* which keeps all that questions ask for within this */
    TIT_SET_BEFORE = 3, /* earlier channels that questions may reach back to */
};

/* The values that questions are about, once the sizes of samples are told by their values too. */
typedef enum tit_set_axis {
    TIT_SET_LEFT = 0,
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

typedef struct tit_leaf_set {
    uint64_t of[TIT_SET_WORDS];
} tit_leaf_set;

/* Two values that share a table, with a set for each pair of their levels. */
enum {
    TIT_SET_PAIRS = 5 + TIT_SET_BEFORE,
};

typedef struct tit_leaf_answer {
    uint32_t first; /* where the slots of its code start */
    int32_t offset;
    uint32_t predictor;
    uint32_t code;
} tit_leaf_answer;

/* The rows, or the columns, up to and with the last one that a set holds for. */
typedef struct tit_set_stretch {
    uint32_t last;
    tit_leaf_set set;
} tit_set_stretch;

typedef struct tit_leaf_sets {
    uint32_t words; /* of a set that are in use */
    uint32_t predictors; /* a bit for each one */
    uint32_t earlier; /* channels that are asked about */
    bool uses[TIT_SET_PAIRS];
    uint16_t *levels[TIT_SET_AXES]; /* for each value, from -TIT_SET_REACH on, where its sets start in their table */
    tit_leaf_set *pairs[TIT_SET_PAIRS];
    tit_set_stretch *rows;
    tit_set_stretch *columns; /* or null when nothing asks for them */
    tit_leaf_answer answers[TIT_SET_LEAVES];
    void *memory;
} tit_leaf_sets;

/* sets stays null when the tree has too many leaves, or asks for something else. */
titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_read_tree *tree, uint32_t log_alphabet,
                                   tit_leaf_sets **sets);
void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets);

#endif
