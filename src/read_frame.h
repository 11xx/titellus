#ifndef TIT_READ_FRAME_H
#define TIT_READ_FRAME_H

#include "read_header.h"
#include "read_modular.h"
#include "read_patches.h"
#include "read_tints.h"

/*
 * A frame of a file that is being read: what its header says, the part that all groups share, and the samples that are
 * kept of it between calls.
 */
enum {
    TIT_PLANES = 3 + TIT_MAX_EXTRAS,
    TIT_NO_FRAME = -1,
};

typedef struct tit_area {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} tit_area;

/* What groups that are read side by side need, or null; see read_lanes.h. */
struct tit_lane_plan;
struct tit_slope_lanes;

/*
 * Whether the samples of a group stand ready for patches: not yet, or already, or never, because they need too many
 * bits or have yet to be made from those of the whole frame.
 */
typedef enum tit_mix_state {
    TIT_MIX_NONE = 0,
    TIT_MIX_DONE,
    TIT_MIX_IMPOSSIBLE,
} tit_mix_state;

typedef struct tit_read_frame {
    tit_frame_header header;
    int32_t slots[TIT_SLOTS]; /* the frame that each slot holds when this one is drawn, or TIT_NO_FRAME */
    bool opened; /* the first of those that change while other threads may read what stands above */
    tit_coding *coding; /* that groups may share, or null */
    tit_patches patches;
    tit_modular shared; /* the planes as they are coded; the first ones hold samples */
    uint32_t here; /* how many of them do */
    bool local; /* groups can be finished one by one */
    bool is_late; /* the palette, or all of a small sheet, has yet to be read: see tit_frame_read_late */
    tit_in late;
    struct tit_lane_plan *lanes; /* or null */
    struct tit_slope_lanes *slopes; /* or null, as with lanes */
    bool complete; /* shared holds the finished planes of the whole frame */
    uint8_t *has; /* for each group of a frame that keeps itself: its samples are in kept */
    tit_plane *kept; /* the finished planes of a part of the frame, or of the picture after it */
    tit_area kept_area;
    uint8_t *ink; /* or null; the same for patches, see read_sheet.h */
    uint32_t ink_bytes; /* samples of a pixel in it, 3 or 4 */
    int32_t ink_planes[4]; /* the plane of each of them */
    uint8_t *mixes; /* for each group a tit_mix_state */
    tit_tints tints; /* or none; the ink that the numbers of a palette stand for */
} tit_read_frame;

/* What drawing a frame needs from the picture that it belongs to. */
typedef struct tit_frame_context {
    tit_guard *guard;
    const uint8_t *data; /* the codestream */
    size_t size;
    tit_plane_kinds kinds;
} tit_frame_context;

static inline uint32_t tit_plane_count(const tit_plane_kinds *k) {
    return k->colours + k->extras;
}

tit_area tit_area_of_group(const tit_frame_header *f, uint32_t group);
tit_area tit_area_meet(tit_area a, tit_area b);
static inline bool tit_area_is_empty(tit_area a) {
    return a.width == 0U || a.height == 0U;
}

/* Reads the part of a frame that all groups share. slots holds the headers of the frames in the slots, or null. */
titellus_status tit_frame_open(const tit_frame_context *c, const tit_frame_header *const *slots, bool may_be_late,
                               tit_read_frame *frame);

/*
 * Reads what a frame was opened without. With may_be_late, that is a large palette of numbers that threads read side by
 * side, which is only needed when the first of them become pixels, or all of a sheet that is a single group. Both are
 * long streams, and other threads have enough to do meanwhile.
 */
titellus_status tit_frame_read_late(const tit_frame_context *c, tit_read_frame *frame);

/* Goes back to what the header says, which stays untouched for threads that read it. */
void tit_frame_reset(tit_guard *guard, tit_read_frame *frame, uint32_t planes);

/* Drops the finished planes that were kept. */
void tit_frame_forget(tit_guard *guard, tit_read_frame *frame, uint32_t planes);
void tit_frame_close(tit_guard *guard, tit_read_frame *frame, uint32_t planes);

/*
 * Reads one group into planes that the frame shares, for frames that are not local. Each group has to be read once, by
 * any thread, and then tit_frame_complete by one.
 */
titellus_status tit_frame_read_shared(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group);
titellus_status tit_frame_complete(const tit_frame_context *c, tit_read_frame *frame);

/* The finished samples of a group, before patches. Closing it is up to the caller. */
titellus_status tit_frame_read_group(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                     tit_modular *samples);

/* The number of the stream that brings the planes of a group that are not halved. */
uint32_t tit_frame_group_stream(const tit_frame_header *f, uint32_t group);

/* The stream of a group of a local frame, of which the front has been read. */
typedef struct tit_group_stream {
    const uint8_t *start;
    size_t size;
    uint32_t number;
    tit_in in;
    tit_modular part;
} tit_group_stream;

/* Closing the part is up to the caller, also when this fails. */
titellus_status tit_frame_open_group(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                     tit_group_stream *stream);

/* Undoes the transforms of a part whose planes have been read, and those of the frame, which finishes its samples. */
titellus_status tit_frame_finish_group(const tit_frame_context *c, const tit_read_frame *frame, tit_modular *part);

/* Whether the samples of a frame are the numbers of the colours of one palette, which is its first plane. */
bool tit_frame_is_indexed(const tit_frame_context *c, const tit_read_frame *frame);

/* Hands on the rows of numbers of a group of such a frame. */
titellus_status tit_frame_read_indices(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                       const tit_row_sink *sink);

#endif
