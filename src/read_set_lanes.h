#ifndef TIT_READ_SET_LANES_H
#define TIT_READ_SET_LANES_H

#include "read_lanes.h"

/*
 * Reads eight groups in lock step whose tree was learned from pictures, with the sets of read_leaf_sets.h. A sample
 * waits for the one to its left, and while one group waits, the processor works for the other seven.
 */
typedef struct tit_set_plan tit_set_plan;

/* The frame has the shape of a photograph; see tit_lane_plan_open. */
titellus_status tit_set_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_set_plan **plan);
void tit_set_plan_close(tit_guard *guard, tit_set_plan *plan);

/* Reads like tit_lanes_read, for a plan with sets. */
titellus_status tit_set_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                   tit_lane_batch *batch);

#endif
