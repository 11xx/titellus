#ifndef TIT_READ_DIRECT_H
#define TIT_READ_DIRECT_H

#include "read_frame.h"
#include "read_lanes.h"
#include "read_output.h"

/*
 * A short way for the frames that this library writes last: one palette for all planes with patches that are added or
 * put in place, or a photograph. Rows go from the numbers of their colours to the caller's pixels at once, and patches
 * are put on 8-bit pixels while these are still in the cache. What does not fit goes the general way, to equal pixels.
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
    bool is_seen; /* false when all its colours are zero, and it is added */
} tit_direct;

/* Whether the frame can go this way is told by usable. */
titellus_status tit_direct_open(const tit_frame_context *context, tit_read_frame *frames, uint32_t index,
                                const tit_output *output, bool is_added, tit_direct *direct);
void tit_direct_close(tit_direct *direct);

enum {
    TIT_DIRECT_BAND = 32, /* rows that patches are put on at once */
};

/* A part of a group with a palette while it is drawn. */
typedef struct tit_direct_group {
    const tit_direct *direct;
    uint32_t group;
    tit_area part; /* of the frame */
    uint32_t top; /* of the group */
    uint8_t *origin; /* where the first pixel of the part goes */
    uint32_t *first; /* or null; for each band, and one more, where its part of the next list starts */
    uint32_t *patches; /* those that touch each band, in their order */
    uint8_t *pixels; /* of the last row, before patches */
    uint32_t from; /* the columns of the part in which these are out of date, up to but without to */
    uint32_t to;
    bool puts_patches;
    bool fits;
} tit_direct_group;

/* The group has to be closed in any case. */
titellus_status tit_direct_open_group(const tit_direct *direct, uint32_t group, tit_area part, tit_direct_group *g);
void tit_direct_close_group(tit_direct_group *g);

/* Writes the pixels, with all patches or without any. done stays false when the whole frame has to be drawn anew. */
titellus_status tit_direct_draw(tit_direct_group *g, bool with_patches, bool *done);

/* Puts the patches on a band of finished pixels. False when the whole frame has to be drawn anew. */
bool tit_direct_put_patches(const tit_direct_group *g, uint32_t band);

/* Writes the pixels of parts of up to TIT_MOST_LANES groups of a photograph. */
titellus_status tit_direct_draw_photo(const tit_direct *direct, const uint32_t *groups, const tit_area *parts,
                                      uint32_t count);

#endif
