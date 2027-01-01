#ifndef TIT_READ_LEAF_SETS_H
#define TIT_READ_LEAF_SETS_H

#include "read_questions.h"

/*
 * A tree without its questions. Each question is about one of a few values, and each level of such a value, between
 * two limits, allows a set of leaves. All values together allow a single one, whatever the order of the questions, so
 * finding it takes a look for each value and no way through the tree. What the row above says about a sample can be
 * put together before its row is read, and then only what the sample to the left decides is still open.
 */
enum {
    TIT_SET_WORDS = 16, /* at most, of 64 bits */
    TIT_SET_VECTOR = 4, /* words */
};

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

/* All tables lie one behind the other, so that a loop needs a single pointer for them. */
typedef struct tit_leaf_sets {
    uint32_t words; /* of a set: 1, or a multiple of TIT_SET_VECTOR */
    uint32_t predictors; /* a bit for each one */
    uint32_t earlier; /* channels that are asked about and there */
    uint32_t asked; /* a bit for each pair that decides anything */
    tit_set_stretch *rows;
    tit_set_stretch *columns; /* or null when nothing asks for them */
    tit_leaf_answer answers[64 * TIT_SET_WORDS];
    /* For each value, from -TIT_SET_REACH on, a number of words. Those of a pair together lead to its set. */
    uint16_t levels[TIT_SET_AXES][TIT_SET_LIST];
    uint64_t *sets;
    uint64_t room[];
} tit_leaf_sets;

/* sets stays null when the tree has too many leaves for them, or the tables would become too large. */
titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_questions *questions, uint32_t log_alphabet,
                                   tit_leaf_sets **sets);

/* Whether the sample to the left is asked for beside how far it is from its upper one, and where the gradient is. */
static inline bool tit_sets_ask_left(const tit_leaf_sets *s) {
    return (s->asked & (1U << TIT_PAIR_LEFT | 1U << TIT_PAIR_MISS)) != 0U;
}

void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets);

#endif
