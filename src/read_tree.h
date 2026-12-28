#ifndef TIT_READ_TREE_H
#define TIT_READ_TREE_H

#include "read_codes.h"
#include "tree.h"

enum {
    TIT_PLAIN_PROPERTIES = TIT_BEFORE, /* those that need no earlier channel */
    TIT_BEFORE_PROPERTIES = 4, /* for each earlier channel */
    TIT_PROPERTIES = 256,
    TIT_PREDICTORS = TIT_PREDICT_WIDE + 1,
    TIT_READ_LEAF = -1,
};

/* A question sends a property greater than value to the node next, any other one to the node behind that. */
typedef struct tit_read_node {
    int32_t value; /* of a leaf: added to each prediction */
    uint32_t next; /* of a leaf: the code of its numbers */
    uint32_t multiplier; /* of a leaf */
    int16_t property; /* or TIT_READ_LEAF */
    uint8_t predictor; /* of a leaf */
} tit_read_node;

typedef struct tit_read_tree {
    tit_read_node *nodes; /* the root comes first, and each node before those that it leads to */
    uint32_t count;
    uint32_t height; /* the most questions on a way */
    uint32_t asked; /* a bit for each plain property */
    uint32_t earlier; /* how many earlier channels questions reach back to */
    uint32_t predictors; /* a bit for each one used */
} tit_read_tree;

/* What a symbol of an ANS code stands for. */
typedef struct tit_quick_symbol {
    uint32_t least; /* number, to which raw bits are added */
    uint16_t freq; /* the highest bit marks the start of a copy */
    uint8_t extra; /* raw bits */
    uint8_t shift; /* of these */
} tit_quick_symbol;

/* How the samples of a stream are written: a tree, and the codes that its leaves name. */
typedef struct tit_coding {
    tit_read_tree tree;
    tit_codes codes;
    uint32_t *quick_slots; /* or null; the codes as read_quick.c wants them */
    tit_quick_symbol *quick_symbols;
} tit_coding;

/* Reads a tree of about this many nodes at most, and its codes. Leaves coding empty when it fails. */
titellus_status tit_coding_read(tit_guard *guard, tit_in *in, uint64_t most_nodes, tit_coding *coding);
void tit_coding_close(tit_guard *guard, tit_coding *coding);

/* What is left of a tree when the channel and the stream are known. Fits when it holds as many nodes as the tree. */
void tit_tree_prune(const tit_read_tree *tree, uint32_t channel, uint32_t stream, tit_read_tree *pruned);

static inline bool tit_tree_uses_weighted(const tit_read_tree *tree) {
    return ((tree->asked >> TIT_WEIGHTED_ERROR | tree->predictors >> TIT_PREDICT_WEIGHTED) & 1U) != 0U;
}

static inline const tit_read_node *tit_tree_walk(const tit_read_node *nodes, const int32_t *properties) {
    const tit_read_node *n = nodes;
    while (n->property >= 0) {
        n = nodes + n->next + ((properties[n->property] > n->value) ? 0U : 1U);
    }
    return n;
}

#endif
