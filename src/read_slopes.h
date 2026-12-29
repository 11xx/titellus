#ifndef TIT_READ_SLOPES_H
#define TIT_READ_SLOPES_H

#include "read_frame.h"

/*
 * Reads eight groups of a photograph of any depth in lock step, one in each lane of a vector. It is made for the trees
 * of photo_slopes.h: a cell follows from the steeper slope of the two that make up the gradient and from the slope to
 * the upper right, and has a code and one of two guesses. What else a group has, such as lists of values and colour
 * transforms, is undone the general way.
 */
typedef struct tit_slope_lanes tit_slope_lanes;

enum {
    TIT_SLOPE_GROUPS = 8, /* read together */
};

/* plan stays null when the frame, or the processor, does not allow it. */
titellus_status tit_slope_lanes_open(const tit_frame_context *c, const tit_read_frame *frame, tit_slope_lanes **plan);
void tit_slope_lanes_close(tit_guard *guard, tit_slope_lanes *plan);

/*
 * Reads the finished samples of up to TIT_SLOPE_GROUPS groups. Those that do not fit, or are broken, are left to the
 * general way, and done is false for them. Closing the samples is up to the caller, for all groups and in any case.
 */
titellus_status tit_slope_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const uint32_t *groups,
                                     uint32_t count, tit_modular *samples, bool *done);

#endif
