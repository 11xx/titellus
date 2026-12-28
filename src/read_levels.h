#ifndef TIT_READ_LEVELS_H
#define TIT_READ_LEVELS_H

#include "read_lanes.h"

/*
 * Reads up to sixteen groups of a photograph with prefix codes in lock step, one in each lane of a vector. Samples are
 * predicted by the gradient, and their code follows from two levels: of the steeper slope of the two that make up the
 * gradient, and of the steeper one of two further out. Copies repeat the last number.
 */
typedef struct tit_level_plan tit_level_plan;

/* The frame has the shape of a photograph; see tit_lane_plan_open. */
titellus_status tit_level_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_level_plan **plan);
void tit_level_plan_close(tit_guard *guard, tit_level_plan *plan);

/* Reads like tit_lanes_read, for a plan with levels. */
titellus_status tit_levels_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                tit_lane_batch *batch);

#endif
