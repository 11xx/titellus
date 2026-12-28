#ifndef TIT_READ_CELLS_H
#define TIT_READ_CELLS_H

#include "read_tree.h"

/*
 * A table in place of a tree, for trees that ask only for the row, the samples to the left and above, and slopes with
 * at most two limits each, and whose leaves predict simply: this library writes the numbers of palettes so. The limits
 * of each property split it into levels, and each combination of levels has a cell that tells the leaf.
 */
enum {
    TIT_SLOPES = 3,
    TIT_SLOPE_LIMITS = 2,
    TIT_SLOPE_CELLS = 27, /* three levels of each slope */
    TIT_AXES = TIT_SLOPES + 3,
    TIT_MOST_LEVELS = 64,
    TIT_CELL_PREDICTOR_BITS = 3,
};

typedef enum tit_axis {
    TIT_AXIS_LEFT_SLOPE = 0,
    TIT_AXIS_UP_SLOPE,
    TIT_AXIS_RIGHT_SLOPE,
    TIT_AXIS_LEFT,
    TIT_AXIS_UP,
    TIT_AXIS_ROW,
} tit_axis;

/* The limits of one property in order, each one once. */
typedef struct tit_limit_list {
    int32_t of[TIT_MOST_LEVELS];
    uint32_t count;
} tit_limit_list;

typedef struct tit_cells {
    tit_limit_list limits[TIT_AXES];
    uint32_t sizes[TIT_AXES]; /* cells that a step on each axis counts for */
    uint32_t count;
    uint64_t *of; /* the predictor, above it where the slots of the code start, and in the high half the offset */
    bool alike; /* all leaves predict by the gradient alone, or all by the nearer neighbour */
    bool selects; /* and it is the latter */
} tit_cells;

/*
 * Finds the limits of a tree, and adds them to those that are there. False when it asks for something else, or needs
 * too many cells.
 */
bool tit_cells_measure(const tit_read_tree *tree, tit_cells *cells);

/* Counts the cells anew after limits have changed. False when they are too many. */
bool tit_cells_size(tit_cells *cells);

/* Makes and fills the table for a tree that was measured. */
titellus_status tit_cells_fill(tit_guard *guard, const tit_read_tree *tree, uint32_t log_alphabet, tit_cells *cells);

#endif
