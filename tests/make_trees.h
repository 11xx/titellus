#ifndef TIT_MAKE_TREES_H
#define TIT_MAKE_TREES_H

#include "make_codes.h"
#include "read_tree.h"

enum {
    MAKE_NODES = 8000,
    MAKE_SOME_NODES = 1200, /* at most, in all trees but large ones */
};

/* Trees of any kind, or such as this library writes: for palette numbers, and for photographs in two ways. */
typedef enum make_tree_style {
    MAKE_TREE_ANY = 0,
    MAKE_TREE_NUMBERS,
    MAKE_TREE_PHOTO,
    MAKE_TREE_RUNS, /* as for numbers, with leaves that predict alike, and copies of the last number alone */
    MAKE_TREE_LEVELS, /* the gradient alone, in codes that follow from how steep its surroundings are */
    MAKE_TREE_SLOPES, /* the same from three slopes, some with limits that none reaches, and with the wide mean too */
    MAKE_TREE_LEARNED, /* many leaves behind questions of all kinds, all in the way that lanes know */
    MAKE_TREE_LARGE, /* the same with as many leaves as fit */
    MAKE_TREE_STEEPEST, /* first of all asks for the largest number that a file can name, then goes on by slopes */
} make_tree_style;

typedef struct make_tree {
    tit_read_node nodes[MAKE_NODES];
    uint32_t parents[MAKE_NODES];
    uint32_t twins[MAKE_NODES]; /* for each leaf the first one that has to share its code, perhaps itself */
    uint32_t count;
    uint32_t leaves;
    bool is_plain; /* no leaf multiplies its numbers */
} make_tree;

/* False when the tree becomes too large. */
bool make_writer_tree(maker *m, make_tree_style style, make_tree *t);

#endif
