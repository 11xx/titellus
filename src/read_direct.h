#ifndef TIT_READ_DIRECT_H
#define TIT_READ_DIRECT_H

#include "read_frame.h"
#include "read_lanes.h"
#include "read_output.h"

/*
 * A short way for the frames that this library writes last: one palette for all planes with patches that are added or
 * put in place, or a photograph. The numbers of colours become the caller's pixels without samples in between, and
 * patches are put on 8-bit pixels while these are still in the cache. What does not fit goes the general way, to equal
 * pixels.
 */
typedef struct tit_direct {
    const tit_frame_context *context;
    tit_read_frame *frames;
    tit_read_frame *frame;
    const tit_output *output;
    bool usable;
    uint32_t *colours; /* pixels as they stand in memory, and one more that numbers outside of the palette lead to */
    uint32_t count;
    int32_t planes[4]; /* what stands in each byte of a pixel, or TIT_NO_ALPHA */
    bool has_avx2;
    bool is_added; /* to pixels that are there */
} tit_direct;

/* Whether the frame can go this way is told by usable. */
titellus_status tit_direct_open(const tit_frame_context *context, tit_read_frame *frames, uint32_t index,
                                const tit_output *output, bool is_added, tit_direct *direct);
void tit_direct_close(tit_direct *direct);

/* Puts down the pixels that numbers stand for. False when one lies outside of the palette. */
bool tit_direct_put_colours(const tit_direct *direct, const int32_t *numbers, uint32_t width, uint8_t *to);

/* Adds the bytes of a row to those that are there. False when a sum lies outside of what 8 bits show. */
bool tit_direct_add_row(const tit_direct *direct, const uint8_t *from, size_t count, uint8_t *to);

/*
 * Puts what lies on an area of the frame of a patch on finished pixels, of which origin is the first one of the area.
 * False when the whole frame has to be drawn anew.
 */
bool tit_direct_put_patch(const tit_direct *direct, const tit_patch *patch, tit_area area, uint8_t *origin);

/* Writes the pixels of parts of up to TIT_MOST_LANES groups of a photograph. */
titellus_status tit_direct_draw_photo(const tit_direct *direct, const uint32_t *groups, const tit_area *parts,
                                      uint32_t count);

#endif
