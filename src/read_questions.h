#ifndef TIT_READ_QUESTIONS_H
#define TIT_READ_QUESTIONS_H

#include "read_tree.h"

/* What a tree asks, sorted by what the questions are about, for tables that find leaves without walking through it. */
enum {
    TIT_SET_LEAVES = 4096,
    TIT_SET_SAMPLE = 1024, /* no sample may be larger, without its sign, */
    TIT_SET_REACH = 4 * TIT_SET_SAMPLE, /* which keeps all that questions ask for within this */
    TIT_SET_VALUES = 2 * TIT_SET_REACH + 1,
    /* From one list of them to the next: not near a multiple of 4 KiB, or those around zero would share cache lines. */
    TIT_SET_LIST = TIT_SET_VALUES + 191,
    TIT_SET_BEFORE = 3, /* earlier channels that questions may reach back to */
    TIT_MOST_LIMITS = 1023, /* of one value */
};

/* The values that questions are about, once the sizes of samples are told by their values too. */
typedef enum tit_set_axis {
    TIT_SET_LEFT = 0, /* the first six wait for the sample to the left */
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

/* The values at which answers change, in order: each is the last one of its level. */
typedef struct tit_limits {
    int32_t of[TIT_MOST_LIMITS];
    uint32_t count;
} tit_limits;

typedef struct tit_questions {
    const tit_read_tree *tree;
    uint32_t earlier; /* channels that are asked about and there */
    tit_limits values[TIT_SET_AXES];
    tit_limits rows;
    tit_limits columns;
    uint32_t *first_leaf; /* of all below a node, which follow one another */
    uint32_t *leaves; /* below it */
} tit_questions;

typedef struct tit_leaf_answer {
    uint32_t first; /* where the slots of its code start */
    int32_t offset;
    uint32_t predictor;
    uint32_t code;
} tit_leaf_answer;

/* Rows or columns of the same level. */
typedef struct tit_set_stretch {
    uint32_t last; /* of them */
    uint32_t place; /* what stands for them in the tables */
} tit_set_stretch;

/* questions stays null when the tree has too many leaves, or asks for something else. earlier channels are there. */
titellus_status tit_questions_open(tit_guard *guard, const tit_read_tree *tree, uint32_t earlier,
                                   tit_questions **questions);
void tit_questions_close(tit_guard *guard, tit_questions *questions);

/* What a question is about: a value, or its size. Negative for the channel, the row and others that are no value. */
int32_t tit_axis_of(int16_t property, bool *is_size);

/* Lists for each value, from -TIT_SET_REACH on, a number that grows by step from level to level. */
void tit_fill_levels(const tit_limits *list, uint32_t start, uint32_t step, uint16_t *levels);

/* How many levels of a value lie below zero. */
uint32_t tit_level_of_zero(const tit_limits *list);

/* What the leaf at a node says. */
tit_leaf_answer tit_leaf_answer_of(const tit_read_node *leaf, uint32_t log_alphabet);

#endif
