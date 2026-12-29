#ifndef TIT_READ_NUMBERS_H
#define TIT_READ_NUMBERS_H

#include "read_lanes.h"

/*
 * Reads groups of palette numbers side by side, one in each lane of one or two vectors of eight. The groups may share a
 * palette or bring one each. Leaves come out of a table of cells; copies are rare in them, and their lanes take numbers
 * from what was read before while the others go on. Groups that do not fit, or are broken, are left to the general way.
 */
typedef struct tit_number_plan tit_number_plan;

/* plan stays null when the frame, or the processor, does not allow it. */
titellus_status tit_number_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_number_plan **plan);
void tit_number_plan_close(tit_guard *guard, tit_number_plan *plan);

/* These do what those for lanes of photographs do; see read_lanes.h. */
titellus_status tit_numbers_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_number_plan *plan,
                                 tit_lane_batch *batch);
void tit_numbers_store(tit_lane_batch *batch, const tit_lane_target *targets);

#endif
