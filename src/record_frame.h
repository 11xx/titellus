#ifndef TIT_RECORD_FRAME_H
#define TIT_RECORD_FRAME_H

#include "entropy.h"
#include "frame.h"
#include "record_moves.h"
#include "titellus.h"

/* A frame of a recording that is complete but for its header, which has to wait for how long the frame is shown. */
typedef struct tit_waiting_frame {
    tit_frame frame; /* without sections */
    tit_showing showing;
    tit_bits body; /* all that stands behind the fields of its header */
    uint32_t taken; /* a bit for each slot that its sheets are in */
} tit_waiting_frame;

/* How a still picture becomes a frame. */
typedef struct tit_reframing {
    tit_showing showing;
    tit_moves
        *moves; /* cut from the picture in moves_slot, or null; they are sorted, and stand for places on the picture */
    uint32_t moves_slot;
    bool has_middle; /* a patch with all of the sheet in middle_slot, as far as the frame goes, is added at the end */
    uint32_t middle_slot;
    uint32_t sheet_slots; /* the first so many slots are free for sheets */
} tit_reframing;

/*
 * Turns a file of titellus_write without alpha into a frame. Its sheets are appended to sheets, complete. When it has
 * more of them than there are slots, or needs wider numbers than a recording promises, fits becomes false and nothing
 * else changes. Both outputs have their memory from malloc; the body of the frame is written over.
 */
titellus_status tit_reframe(const uint8_t *file, size_t size, const tit_reframing *how, tit_bits *sheets,
                            tit_waiting_frame *waiting, bool *fits);

/* Appends the frame with its header. */
bool tit_put_waiting(tit_bits *out, const tit_waiting_frame *waiting);

#endif
