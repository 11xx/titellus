#ifndef TIT_GRID_H
#define TIT_GRID_H

#include "regions.h"
#include "rhythm.h"

/*
 * Letters that stand in cells of one size, as in terminals and editors, are told apart cell by cell, which takes much
 * less than to look for marks that hang together. The lines of a pane that are worth it become ground in the maps,
 * in one colour behind each cell, so that all others see nothing there.
 */
/* A cell unlike all before it. */
typedef struct tit_grid_cell {
    uint64_t hash;
    uint32_t x; /* in the picture */
    uint32_t y;
    uint32_t base;
    uint32_t uses;
    uint32_t strip; /* one more than its number, or 0 */
    uint32_t start; /* of the cell within the strip */
    uint16_t left; /* the box of what is not the base, within the cell */
    uint16_t top;
    uint16_t end;
    uint16_t bottom;
    uint32_t ink; /* pixels that are not the base */
} tit_grid_cell;

/* New cells side by side, a word on the sheet, cut to what is not the base. */
typedef struct tit_strip {
    uint32_t left; /* where that begins, within the first cell */
    uint32_t top;
} tit_strip;

typedef struct tit_grid {
    tit_rhythm rhythm;
    const tit_view *view;
    uint32_t columns; /* of all panes */
    bool has_long_vectors; /* and cells that are wide enough for them */
    uint8_t *is_line_taken; /* for each line its panes */
    uint64_t *numbers; /* of the cells of each line, pane by pane; 0 where only the base is seen */
    uint32_t *bases; /* the colours that they stand on */
    tit_grid_cell *cells; /* by their numbers; the first is none */
    size_t cell_capacity;
    uint32_t cell_count;
    uint32_t *slots;
    uint32_t slot_shift;
    tit_strip *strips;
    uint32_t strip_count;
    uint32_t first_word; /* of those that are strips */
    bool is_taken; /* or else there is no grid, and nothing in it but memory */
} tit_grid;

/*
 * Looks for a grid whose cells come often enough. When there is one, its lines become even in the maps, which are
 * complete but for the ground. False when memory runs out, unless the page can be written without a grid then.
 */
bool tit_find_grid(tit_grid *g, tit_pool *pool, const tit_maps *maps, const tit_view *view);

/* Adds the lines of the grid to the ground, once that of the rest has been found. */
void tit_lay_grid(const tit_grid *g, const tit_maps *maps);

/* The colour that the ground has from a pixel on, if a cell of a line that is taken begins there. */
bool tit_grid_begins(const tit_grid *g, uint32_t x, uint32_t y, uint32_t *colour);

/* Whether a region covers some of the grid, which then cannot be used. */
bool tit_grid_is_covered(const tit_grid *g, const tit_regions *regions);

void tit_free_grid(tit_grid *g);

#endif
