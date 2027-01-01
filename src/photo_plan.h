#ifndef TIT_PHOTO_PLAN_H
#define TIT_PHOTO_PLAN_H

#include "photo_rows.h"
#include "tree.h"

/*
 * Chooses how each cell is predicted and in which code it is written, and says the same as a decision tree. All of it
 * rests on counts of tokens in a sample of the pixels.
 */
enum {
    TIT_PHOTO_NUMBER_BITS = 11, /* larger numbers cannot be written; the gradient never leaves any */
    TIT_PHOTO_NUMBERS = 1 << TIT_PHOTO_NUMBER_BITS,
    TIT_PHOTO_TOKENS = 48, /* of these numbers, with the finest config, filled up to a multiple of 8 */
    TIT_PHOTO_LOG_TOKENS = 6,
    TIT_PHOTO_MAX_CODES = 32,
    TIT_PHOTO_CONFIGS = 3,
};

/* From fine to coarse. A code whose large numbers are rare is better off with few tokens for them. */
extern const tit_uint_config tit_photo_configs[TIT_PHOTO_CONFIGS];

typedef uint32_t tit_token_counts[TIT_PHOTO_TOKENS];

/* The levels that are told apart at all, each a run of the finer ones: small pictures cannot pay for all of them. */
typedef struct tit_grid {
    bool is_light; /* for channels in which nothing is weighed, as in photo_rows.h */
    uint8_t errors;
    uint8_t befores;
    uint8_t slopes;
    uint8_t error[TIT_ERROR_LEVELS]; /* the first of the finer levels in each */
    uint8_t before[TIT_BEFORE_LEVELS];
    uint8_t slope[TIT_MOST_SLOPE_LEVELS];
} tit_grid;

/* A light grid never has more boxes than the other for as many pixels. */
const tit_grid *tit_photo_choose_grid(uint64_t pixels, bool is_light);

/* Finds the box of the grid that holds each cell of a channel. There are as many cells as the finer levels make up. */
void tit_grid_list_boxes(const tit_grid *grid, uint16_t box_of[TIT_CHANNEL_CELLS]);

static inline uint32_t tit_grid_boxes(const tit_grid *grid) {
    return (uint32_t)grid->errors * grid->befores * grid->slopes;
}

/* What was counted in a box of the grid, for each guess. */
typedef struct tit_box_counts {
    tit_token_counts of[TIT_GUESSES];
} tit_box_counts;

/* Where the levels of a channel are cut into regions, by their numbers in the grid. */
typedef struct tit_channel_cuts {
    bool error[TIT_ERROR_LEVELS]; /* before this level */
    bool before[TIT_ERROR_LEVELS][TIT_BEFORE_LEVELS]; /* for the part that begins at this level of errors */
    uint16_t slopes[TIT_ERROR_LEVELS][TIT_BEFORE_LEVELS]; /* bit i: slope level i + 1 is apart from those below it */
} tit_channel_cuts;

typedef struct tit_cell_plan {
    uint8_t code;
    uint8_t guess;
} tit_cell_plan;

typedef struct tit_photo_plan {
    tit_cell_plan boxes[TIT_PHOTO_CELLS]; /* those of a channel behind all of the one before */
    tit_token_counts counts[TIT_PHOTO_MAX_CODES]; /* with the config of the code */
    uint8_t configs[TIT_PHOTO_MAX_CODES];
    uint32_t codes;
    tit_tree tree;
} tit_photo_plan;

typedef struct tit_plan_limits {
    const tit_grid *grids[2]; /* of channels that are weighed, and of light ones */
    uint32_t boxes; /* from one channel to the next */
    uint32_t channels;
    uint32_t most_codes;
    float share; /* one pixel in so many was counted; 1 says that every number to be written was seen */
    uint32_t max_leaves; /* of the tree */
    bool is_light[TIT_PHOTO_CHANNELS]; /* nothing is weighed */
    bool plain; /* without vector instructions, for the same result */
} tit_plan_limits;

static inline const tit_grid *tit_grid_of(const tit_plan_limits *limits, uint32_t channel) {
    return limits->grids[limits->is_light[channel] ? 1 : 0];
}

/* Keeps a box from the weighted guess, some of whose numbers there cannot be written. */
void tit_photo_forbid_weighted(tit_box_counts *box);

void tit_photo_cut_channel(tit_channel_cuts *cuts, const tit_box_counts *counts, uint32_t channel,
                           const tit_plan_limits *limits);

/* cuts has an entry for each channel, and counts one for each box of each channel. False when memory runs out. */
bool tit_photo_make_plan(tit_photo_plan *plan, const tit_box_counts *counts, const tit_channel_cuts *cuts,
                         const tit_plan_limits *limits);

#endif
