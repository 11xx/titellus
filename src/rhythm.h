#ifndef TIT_RHYTHM_H
#define TIT_RHYTHM_H

#include "ground.h"

/*
 * Terminals and editors set letters in cells of one size. That shows in the maps of likeness: lines come back at a
 * steady distance, and between letters some columns stay blank more often than others, each at the width of a cell.
 */
enum {
    TIT_MOST_PANES = 8,
    TIT_MOST_CELL_HEIGHT = 64,
    TIT_MOST_CELL_WIDTH = 40,
};

/* Cells side by side, between two edges that go down through most of a page. */
typedef struct tit_pane {
    uint32_t x;
    uint32_t end; /* of the pixels, up to the next edge */
    uint32_t columns; /* whole cells, however they stand in the pane */
    uint32_t blankest; /* column of a cell that began at x */
    uint32_t ink[TIT_MOST_CELL_WIDTH]; /* in how many of the cells seen a column holds some */
} tit_pane;

typedef struct tit_rhythm {
    uint32_t cell_width;
    uint32_t cell_height;
    uint32_t y; /* of the first line */
    uint32_t lines;
    tit_pane panes[TIT_MOST_PANES]; /* from left to right */
    uint32_t pane_count;
} tit_rhythm;

/*
 * Whether a page may be set in cells, and in which. This looks at a part of the maps only and says nothing about what
 * the cells hold. False also when memory runs out, as a page can be written without.
 */
bool tit_find_rhythm(tit_rhythm *found, const tit_maps *maps, uint32_t width);

#endif
