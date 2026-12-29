#ifndef TIT_READ_SHEET_H
#define TIT_READ_SHEET_H

#include "read_frame.h"
#include "read_lanes.h"

/*
 * Earlier frames that patches are taken from, for the short way: their samples stand mixed, four of 16 bits for each
 * pixel, in the order of the caller's bytes. A place without a sample holds 0.
 */

/* Makes room for the samples of a frame without patches, or keeps what is there when planes asks for the same. */
titellus_status tit_sheet_reserve(const tit_frame_context *context, const int32_t *planes, tit_read_frame *sheet);

/*
 * Reads up to TIT_MOST_LANES groups of a frame that was reserved, but more than one only if it has a lane plan. Several
 * threads may do so at once with different groups. Those with samples that need more bits are marked.
 */
titellus_status tit_sheet_read(const tit_frame_context *context, tit_read_frame *sheet, const uint32_t *groups,
                               uint32_t count);

/* Whether all groups that an area touches could be mixed. */
bool tit_sheet_has(const tit_read_frame *sheet, uint32_t left, uint32_t top, uint32_t width, uint32_t height);

#endif
