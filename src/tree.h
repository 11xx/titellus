#ifndef TIT_TREE_H
#define TIT_TREE_H

#include "entropy.h"

/*
 * The decision tree in front of a group's pixels. It asks for properties of the pixels already known and ends in a
 * leaf that says how the next one is predicted and which code it is written in.
 */
enum {
    TIT_TREE_NODES = 8192,
    TIT_TREE_LEAVES = 8192, /* of a tree as it is written, where a subtree that several questions lead to is repeated */
    TIT_TREE_SYMBOLS = 64, /* at most, of the codes that a tree and a map of contexts are written in */
    TIT_TREE_FREE_NODES = 1024, /* a reader allows a frame as many, and one more for so many samples: */
    TIT_TREE_NODE_SAMPLES = 16,
};

/* The format's numbers for what a question may ask. up, left and so on are pixels around the one to be coded. */
typedef enum tit_property {
    TIT_CHANNEL = 0,
    TIT_STREAM = 1,
    TIT_ROW = 2,
    TIT_COLUMN = 3,
    TIT_UP_SIZE = 4, /* without its sign */
    TIT_LEFT_SIZE = 5,
    TIT_UP = 6,
    TIT_LEFT = 7,
    TIT_LEFT_LESS_GUESS = 8, /* left less the property below, of the pixel to the left */
    TIT_GRADIENT = 9, /* left and up less upper left */
    TIT_LEFT_SLOPE = 10, /* left less upper left */
    TIT_UP_SLOPE = 11, /* upper left less up */
    TIT_RIGHT_SLOPE = 12, /* up less upper right */
    TIT_UPPER_SLOPE = 13, /* up less the one above it */
    TIT_OUTER_SLOPE = 14, /* left less the one before it */
    TIT_WEIGHTED_ERROR = 15, /* the largest error of the weighted predictor nearby */
    /* Four for each earlier channel of the same size, the nearest one first: size, value, and both less the gradient,
       which is kept between left and up. */
    TIT_BEFORE = 16,
    TIT_LEAF = UINT8_MAX,
} tit_property;

typedef enum tit_predictor {
    TIT_PREDICT_ZERO = 0,
    TIT_PREDICT_LEFT = 1,
    TIT_PREDICT_UP = 2,
    TIT_PREDICT_MEAN = 3, /* of left and up */
    TIT_PREDICT_SELECT = 4, /* left or up, whichever is nearer to the gradient */
    TIT_PREDICT_GRADIENT = 5, /* kept between left and up */
    TIT_PREDICT_WEIGHTED = 6,
    TIT_PREDICT_UPPER_RIGHT = 7,
    TIT_PREDICT_UPPER_LEFT = 8,
    TIT_PREDICT_LEFT_LEFT = 9,
    TIT_PREDICT_MEAN_LEFT_UPPER_LEFT = 10,
    TIT_PREDICT_MEAN_UPPER_LEFT_UP = 11,
    TIT_PREDICT_MEAN_UP_UPPER_RIGHT = 12,
    TIT_PREDICT_WIDE = 13, /* a mean of six neighbours */
} tit_predictor;

typedef struct tit_node {
    tit_property property;
    union {
        struct {
            int32_t threshold;
            uint16_t above; /* where to go on when the property is greater */
            uint16_t below;
        } question;
        struct {
            tit_predictor predictor;
            int32_t offset;
            uint8_t code;
        } leaf;
    } data;
} tit_node;

typedef struct tit_tree {
    tit_node nodes[TIT_TREE_NODES]; /* the root comes first */
    uint32_t count;
} tit_tree;

/* How many leaves readers allow the tree of a frame with so many samples. There is a question for each but one. */
static inline uint32_t tit_most_leaves(uint64_t samples) {
    const uint64_t leaves = (TIT_TREE_FREE_NODES + samples / TIT_TREE_NODE_SAMPLES) / 2U;
    return (leaves < TIT_TREE_LEAVES) ? (uint32_t)leaves : TIT_TREE_LEAVES;
}

uint32_t tit_add_question(tit_tree *tree, tit_property property, int32_t threshold);
uint32_t tit_add_leaf(tit_tree *tree, tit_predictor predictor, int32_t offset, uint8_t code);

/* Adds a question that leads to one of two parts, unless both say the same. Returns where to begin. */
uint32_t tit_ask(tit_tree *tree, tit_property property, int32_t threshold, uint32_t below, uint32_t above);

/* Appends the tree, and fills map with the code of each leaf in the order in which the format numbers them. */
bool tit_put_tree(tit_bits *w, const tit_tree *tree, uint8_t *map, uint32_t *leaves, tit_code_scratch *scratch);

/* Appends the list that gives each context its code. */
bool tit_put_context_map(tit_bits *w, const uint8_t *map, uint32_t contexts, tit_code_scratch *scratch);

#endif
