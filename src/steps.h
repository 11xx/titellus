#ifndef TIT_STEPS_H
#define TIT_STEPS_H

#include "indexed.h"
#include "rows.h"

/*
 * Frames whose rows are given as steps, places where the number of the colour changes. What it costs to write them
 * follows from the steps and not from the pixels.
 */
enum {
    TIT_STEPS_GROUP = 1024,
};

/* The rows of a band. Each has a step at its first pixel. */
typedef struct tit_step_rows {
    const tit_step *steps; /* a colour here is its place in the palette */
    const uint32_t *ends; /* for each row, the end of its steps, which begin where those of the row above end */
} tit_step_rows;

typedef struct tit_stepped {
    tit_frame frame; /* with TIT_STEPS_GROUP */
    const tit_step_rows *bands;
    uint32_t band_rows; /* of all bands but the last */
    const int32_t *palette; /* first channel first */
    uint32_t colours; /* at most TIT_MAX_PALETTE */
    uint32_t channels;
    bool has_slopes; /* numbers near each other stand for colours that are, so a guess goes on as the neighbours do */
} tit_stepped;

/* Codes the frame, to which patches can be added. False when memory runs out. */
bool tit_code_steps(tit_indexed_code *code, tit_pool *pool, const tit_stepped *stepped);

#endif
