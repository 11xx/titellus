#ifndef TIT_LEARNED_TREE_H
#define TIT_LEARNED_TREE_H

#include "learned_samples.h"
#include "pool.h"
#include "tree.h"

enum {
    TIT_LEARNED_LEAVES = 250, /* of a part, at most, so that the number of one fits into a byte */
    TIT_LEARNED_PARTS = 4,
    TIT_ALL_LEAVES = TIT_LEARNED_LEAVES * TIT_LEARNED_PARTS,
};

/* A tree whose leaves are numbered from below to above. Their codes are still open. */
typedef struct tit_learned_tree {
    tit_tree tree;
    uint16_t roots[TIT_LEARNED_PARTS]; /* the nodes that the branches of the parts begin with */
    uint16_t first[TIT_LEARNED_PARTS]; /* and the first leaf of each */
    uint32_t leaves;
    float bits; /* of all numbers of the planes and their codes, about */
} tit_learned_tree;

/*
 * Grows a tree in which each question saves more bits than it takes, the one that saves most first. The records lose
 * their order. With several parts, each of them is of the channel with its number, and gets a branch that is grown for
 * it alone. All branches together have at most so many leaves. The pool, which may be null, does that side by side.
 * Null when memory runs out.
 */
tit_learned_tree *tit_learned_grow(tit_learned_samples *parts, uint32_t count, uint32_t most, tit_pool *pool);
void tit_learned_tree_close(tit_learned_tree *tree);

#endif
