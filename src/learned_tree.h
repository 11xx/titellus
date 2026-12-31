#ifndef TIT_LEARNED_TREE_H
#define TIT_LEARNED_TREE_H

#include "learned_samples.h"
#include "tree.h"

enum { TIT_LEARNED_LEAVES = 250 }; /* at most, so that a context fits into a byte with some to spare */

/* A tree, and the leaf that each sample ends in with the number that is written there. */
typedef struct tit_learned_tree {
    tit_tree tree;
    uint32_t leaves;
    float bits; /* of all numbers and their codes, about */
    uint8_t *contexts;
    uint16_t *numbers;
} tit_learned_tree;

/* Grows a tree in which each question saves more bits than it takes. Null when memory runs out. */
tit_learned_tree *tit_learned_grow(const tit_learned_samples *samples);
void tit_learned_tree_close(tit_learned_tree *tree);

#endif
