#ifndef TIT_ROWS_H
#define TIT_ROWS_H

#include "grid.h"

/*
 * What the maps of a picture say, row by row. The ground of a row is a list of steps, places where its colour changes.
 * Marks are the pixels that are not ground. Behind each stretch of them the ground goes on in one colour, its base.
 * Stretches with little ground between them, all of that colour, are one mark.
 */
typedef struct tit_step {
    uint32_t x;
    uint32_t colour;
} tit_step;

typedef struct tit_mark {
    uint32_t x;
    uint32_t end;
    uint32_t base;
    uint32_t ink; /* pixels that are not ground */
    uint32_t region; /* one more than its number, or 0 */
    uint32_t word; /* the number of the group of marks that it belongs to */
} tit_mark;

enum {
    TIT_MARK_REACH = 2, /* pixels of even ground between marks of a word */
};

/* Behind a region the ground is black, so its pixels stay as they are when the ground is taken off. */
#define TIT_REGION_BASE 0U

/* Neighbouring rows of a picture. */
typedef struct tit_band {
    uint32_t first;
    uint32_t rows;
    uint32_t *step_ends; /* for each row, the end of its steps, which begin where those of the row above end */
    uint32_t *mark_ends;
    tit_step *steps;
    size_t step_capacity;
    tit_mark *marks;
    size_t mark_capacity;
    uint32_t *parents; /* of each mark, one that belongs to the same word and comes no later */
    size_t parent_capacity;
} tit_band;

/* Reads the rows of a band, whose first and rows are set. False when memory runs out. */
bool tit_read_band(tit_band *band, const tit_view *view, const tit_maps *maps, const tit_regions *regions,
                   const tit_grid *grid);
void tit_free_band(tit_band *band);

static inline uint32_t tit_band_steps(const tit_band *band, uint32_t row) {
    return (row == 0U) ? 0U : band->step_ends[row - 1U];
}

static inline uint32_t tit_band_marks(const tit_band *band, uint32_t row) {
    return (row == 0U) ? 0U : band->mark_ends[row - 1U];
}

#endif
