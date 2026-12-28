#ifndef TIT_READ_PAIRS_H
#define TIT_READ_PAIRS_H

#include "read_lanes.h"
#include "read_pairs_plan.h"

/*
 * Reads up to sixteen groups of files of photo_pairs.h in lock step, one in each lane of a vector. As the code of every
 * number follows from the row above, or from the first channel, numbers of one stream need not wait for each other's
 * samples: a run of them is taken out of each stream first, and then all lanes are finished together.
 */
typedef struct tit_pairs_work tit_pairs_work;

/* Reads the first channel of the groups of a batch. The others are read while they are stored. */
titellus_status tit_pairs_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_pairs_plan *plan,
                               tit_lane_batch *batch);
void tit_pairs_store(tit_lane_batch *batch, const tit_lane_target *targets);
void tit_pairs_close(tit_guard *guard, tit_pairs_work *work);

#endif
