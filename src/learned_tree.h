#ifndef TIT_LEARNED_TREE_H
#define TIT_LEARNED_TREE_H

#include "learned_samples.h"
#include "tree.h"

enum {
    TIT_LEARNED_LEAVES = 250, /* at most, so that a context fits into a byte with some to spare */
    TIT_LEARNED_TOKENS = 48,
    TIT_LEARNED_COUNTED = 1 << 11, /* numbers from here on count as the one before */
};
static const tit_uint_config tit_learned_config = {.split = 4, .msb = 2, .lsb = 0};

/* A tree whose leaves have codes of their own, numbered from below to above. */
typedef struct tit_learned_tree {
    tit_tree tree;
    uint32_t leaves;
    uint32_t counts[TIT_LEARNED_LEAVES][TIT_LEARNED_TOKENS]; /* of the samples' numbers, by the config above */
    float bits; /* of all numbers of the planes and their codes, about */
} tit_learned_tree;

/*
 * Grows a tree in which each question saves more bits than it takes, the one that saves most first. The records lose
 * their order. Null when memory runs out.
 */
tit_learned_tree *tit_learned_grow(tit_learned_samples *samples);
void tit_learned_tree_close(tit_learned_tree *tree);

#endif
