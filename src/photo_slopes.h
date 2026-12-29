#ifndef TIT_PHOTO_SLOPES_H
#define TIT_PHOTO_SLOPES_H

#include "slope_stream.h"

/*
 * A quick way to describe the samples of photographs of any depth. How far a guess may be off is told by two levels:
 * that of the steeper slope of the two that make up the gradient, and that of the slope to the upper right. Where these
 * lie is taken from the picture. Each cell of two levels has the guess that suits it: the gradient, or a mean of all
 * neighbours, which is better where there is noise.
 */
enum {
    TIT_SLOPE_INNER = 8, /* levels */
    TIT_SLOPE_OUTER = 3,
    TIT_SLOPE_CELLS = TIT_SLOPE_INNER * TIT_SLOPE_OUTER,
    TIT_SLOPE_GUESSES = 2,
    TIT_SLOPE_PADDING = 8, /* samples before and behind a row that may be read and changed */
};

/* How often sizes of slopes occur, by their tokens. */
typedef struct tit_slope_sizes {
    uint32_t inner[TIT_SLOPE_TOKENS];
    uint32_t outer[TIT_SLOPE_TOKENS];
} tit_slope_sizes;

/* What is known of a channel. A slope is on the level that says how many limits it is steeper than. */
typedef struct tit_slope_plan {
    int32_t inner[TIT_SLOPE_INNER - 1]; /* INT32_MAX where there are fewer */
    int32_t outer[TIT_SLOPE_OUTER - 1];
    uint32_t means; /* a bit for each cell whose guess is the mean */
} tit_slope_plan;

/* A row and those above it, which are null where there are none. */
typedef struct tit_slope_rows {
    int32_t *at;
    int32_t *up;
    int32_t *up_up;
    uint32_t width;
} tit_slope_rows;

void tit_slopes_measure(tit_slope_sizes *sizes, const tit_slope_rows *rows);
void tit_slopes_set_limits(tit_slope_plan *plan, const tit_slope_sizes *sizes);

/* Writes the numbers of a row as slope_stream.h has them, each with the tag of its cell on top. */
void tit_slopes_describe(const tit_slope_plan *plan, const tit_slope_rows *rows, const uint32_t tags[TIT_SLOPE_CELLS],
                         uint32_t *numbers);

/*
 * Chooses the guesses from the counts of the cells, which come once for each guess, and gives the counts of those that
 * were chosen. Every token below tokens gets a place.
 */
void tit_slopes_choose(tit_slope_plan *plan, uint32_t (*seen)[TIT_SLOPE_TOKENS], uint32_t tokens,
                       uint32_t (*counts)[TIT_TOKENS]);

/* Adds the questions for a channel, whose cells have these codes. Returns where they begin. */
uint32_t tit_slopes_ask(tit_tree *tree, const tit_slope_plan *plan, const uint8_t *codes, uint32_t first_context);

#endif
