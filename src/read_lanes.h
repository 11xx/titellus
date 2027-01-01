#ifndef TIT_READ_LANES_H
#define TIT_READ_LANES_H

#include "read_frame.h"
#include "read_streams.h"

/*
 * Reads eight groups of a photograph in lock step, one in each lane of a vector. It is made for the trees and constants
 * that this library writes: the weighted predictor or the gradient, chosen with the code of a number by how far guesses
 * missed nearby and how steep the surroundings are. Groups that do not fit, or are broken, are left to the general way.
 */
enum {
    TIT_LANE_CHANNELS = 4,
    TIT_MOST_LANES = 2 * TIT_LANES, /* some plans read more groups at once */
    TIT_LANE_COLUMNS = 16, /* that are stored at once, also behind the last one of a row */
    TIT_LANE_LEVELS = 16, /* of errors, or of slopes where nothing is weighed; there are at most 8 of all others */
    TIT_LANE_CELLS = TIT_LANE_LEVELS * 8 * 8,
};

typedef struct tit_lane_channel {
    int16_t error_limits[TIT_LANE_LEVELS - 1]; /* a level counts those exceeded; the rest of a list cannot be */
    int16_t slope_limits[TIT_LANE_LEVELS - 1];
    int16_t before_limits[8];
    uint32_t error_count;
    uint32_t slope_count;
    uint32_t before_count;
    bool is_light; /* no leaf and no question needs the weighted guess; errors are how far the last gradient missed */
    uint16_t leaves[TIT_LANE_CELLS]; /* where the slots of the code start, of those that ask for the predictor */
} tit_lane_channel;

/* What all groups of a frame share. */
typedef struct tit_lane_plan {
    uint32_t channels;
    uint32_t log_alphabet;
    tit_lane_slot *slots; /* of one code behind the other, and all of them again, marked, for the gradient */
    struct tit_number_plan *numbers; /* or null; the groups hold palette numbers then, and nothing else here counts */
    struct tit_pairs_plan *pairs; /* or null; as with levels */
    struct tit_set_plan *sets; /* or null; as with levels, but with ANS codes */
    struct tit_level_plan *levels; /* or null; numbers have prefix codes then, and only channels counts beside it */
    tit_lane_channel of[TIT_LANE_CHANNELS];
} tit_lane_plan;

/* A palette, of which a row holds a channel of all colours: one that groups share, or a lane of those they brought. */
typedef struct tit_lane_colours {
    const int32_t *shared;
    const int16_t *own;
    size_t stride;
    uint32_t count;
    uint32_t shared_count; /* of the whole shared palette */
    int32_t *places; /* or null; where the colours of a group are in the shared palette. They belong to the batch. */
} tit_lane_colours;

/* What eight groups of palette numbers leave behind. */
typedef struct tit_lane_numbers {
    int16_t *samples; /* or null */
    int16_t *palettes; /* that the groups brought, or null */
    size_t row; /* numbers from one row to the next */
} tit_lane_numbers;

/* The groups read together, and their samples or numbers: for each channel, row and column one of every lane. */
typedef struct tit_lane_batch {
    uint32_t count;
    uint32_t lanes; /* TIT_LANES or TIT_MOST_LANES */
    uint32_t groups[TIT_MOST_LANES];
    bool done[TIT_MOST_LANES]; /* the others have to be read the general way */
    uint32_t width; /* of the widest one */
    uint32_t height;
    uint32_t colour_types[TIT_MOST_LANES]; /* the transform to be undone */
    int16_t *samples;
    size_t row; /* numbers from one row to the next */
    size_t channel; /* and from one channel to the next */
    tit_lane_numbers numbers[TIT_MOST_LANES / TIT_LANES];
    tit_lane_colours colours[TIT_MOST_LANES]; /* of groups of palette numbers */
    uint64_t *tints; /* room for the colours of one, and behind them for a shared palette that groups pick from */
    uint32_t tint_count; /* of one */
    struct tit_pairs_work *pairs; /* or null; then samples are only made while they are stored */
} tit_lane_batch;

/* plan stays null when the frame, or the processor, does not allow it. */
titellus_status tit_lane_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_lane_plan **plan);
void tit_lane_plan_close(tit_guard *guard, tit_lane_plan *plan);

/* Whether so many groups are read faster side by side than one after the other. */
bool tit_lane_plan_suits(const tit_lane_plan *plan, uint32_t groups);

/*
 * How many groups a batch should have at most when so many of them are shared among threads. Groups of palette numbers
 * can be read one by one too: that costs three times as much, but each is done in a third of the time.
 */
uint32_t tit_lane_plan_groups(const tit_lane_plan *plan, uint32_t groups, uint32_t threads);

/* Reads the groups that are listed in batch. Frees nothing: samples belong to the batch until it is closed. */
titellus_status tit_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                               tit_lane_batch *batch);
void tit_lanes_close(tit_guard *guard, tit_lane_batch *batch);

#if TIT_X86
/* Reads the front of a group. Whatever is wrong with it is left to the general way to find. */
bool tit_lane_open(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan, uint32_t group,
                   uint32_t *colour_type, tit_lane_stream *stream);

/* Makes room for the samples of a batch, and for some rows more, to which it leads. Null when there is no memory. */
int16_t *tit_lane_reserve(tit_guard *guard, tit_lane_batch *batch, uint32_t channels, uint32_t more_rows);
#endif

/* Below: read_lane_pixels.c. */

/*
 * Where the finished pixels of a lane go. planes says which channel stands in each of the four places of a pixel, or
 * TIT_NO_ALPHA for one that is filled up: with 255 in bytes, and with 0 in mixed samples.
 */
typedef struct tit_lane_target {
    uint8_t *bytes; /* or null, and then mixed is not */
    ptrdiff_t bytes_stride;
    uint32_t pixel_bytes; /* 3 or 4 */
    int16_t *mixed; /* four numbers for each pixel */
    ptrdiff_t mixed_stride; /* in numbers */
    int32_t planes[4];
    tit_area part; /* of the group: only these pixels are written, the first one to where the pointer leads */
} tit_lane_target;

#if TIT_X86
/* Writes row y of the lanes that are done. rows are those of the channels, with what lanes hold side by side. */
void tit_lanes_store_row(const tit_lane_batch *batch, const int16_t *const rows[], uint32_t channels,
                         const tit_lane_target *targets, uint32_t y);
#endif

/* Writes the lanes that are done, each to its own target. Those that do not fit there are marked as not done. */
void tit_lanes_store(tit_lane_batch *batch, uint32_t channels, const tit_lane_target *targets);

#endif
