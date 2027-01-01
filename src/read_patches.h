#ifndef TIT_READ_PATCHES_H
#define TIT_READ_PATCHES_H

#include "read_codes.h"
#include "read_header.h"
#include "read_modular.h"

/* Small pictures that a frame takes from earlier ones and puts on its own samples. */
typedef struct tit_patch_source {
    uint32_t slot;
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} tit_patch_source;

typedef struct tit_patch {
    uint32_t left;
    uint32_t top;
    uint32_t source;
    uint32_t blends; /* where its list of blends starts, one for the colours and one for each plane behind them */
} tit_patch;

typedef struct tit_patches {
    tit_patch *items; /* a later one lies on top */
    uint32_t count;
    uint32_t capacity;
    tit_patch_source *sources;
    uint32_t source_count;
    uint32_t source_capacity;
    tit_blend *blends;
    uint32_t blend_count;
    uint32_t blend_capacity;
    uint32_t *first; /* for each group of the frame, and one more, where its part of the next list starts */
    uint32_t *touching; /* the patches that touch each group, in their order */
} tit_patches;

/* slots holds the frame that each slot keeps, or null. Leaves patches empty when it fails. */
titellus_status tit_patches_read(tit_guard *guard, tit_in *in, const tit_frame_header *frame,
                                 const tit_frame_header *const *slots, uint32_t extras, tit_patches *patches);
void tit_patches_close(tit_guard *guard, tit_patches *patches);

/* The planes of a picture, colours first, and what their samples mean. */
typedef struct tit_plane_kinds {
    uint32_t colours;
    uint32_t extras;
    int32_t alpha; /* the first one behind the colours that is an alpha, or TIT_NO_ALPHA */
    uint32_t depth; /* of the colours, in bits */
    const uint8_t *extra_depths;
    const bool *extra_is_multiplied; /* an alpha, and what it weighs has been multiplied by it */
} tit_plane_kinds;

/*
 * Puts a row of samples on another one, plane by plane. False when the result has a fraction, or samples are so large
 * that it might need more bits than there are.
 */
bool tit_blend_row(const tit_plane_kinds *kinds, const tit_blend *blends, const int32_t *const *from,
                   int32_t *const *onto, uint32_t width);

#endif
