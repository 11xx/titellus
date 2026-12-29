#ifndef TIT_RECORD_BOXES_H
#define TIT_RECORD_BOXES_H

#include "titellus.h"
#include "view.h"

/*
 * Takes in the frames of a recording, and finds where one differs from the one before, as a few boxes that do not
 * overlap much.
 */
enum {
    TIT_BLOCK_ROWS = 8,
    TIT_MOST_BOXES = 3,
    TIT_BOX_ROOM = 16, /* boxes at once while looking for them */
};

typedef struct tit_boxes {
    titellus_rectangle items[TIT_BOX_ROOM];
    uint32_t count; /* at most TIT_MOST_BOXES in the end */
} tit_boxes;

/*
 * A copy of a frame in pixels of four bytes without gaps, the fourth 255. Each block of rows has a stamp, 0 at first.
 * Where two copies have the same one at the same place, their pixels are the same too.
 */
typedef struct tit_screen {
    uint32_t *pixels;
    uint64_t *stamps;
} tit_screen;

static inline uint32_t tit_block_count(uint32_t height) {
    return height / TIT_BLOCK_ROWS + ((height % TIT_BLOCK_ROWS != 0U) ? 1U : 0U);
}

/*
 * Copies a frame and lists the boxes in which it differs from another copy, or all of it as one when that is null.
 * Without a box there is no copy either. last_stamp is the last one that was given out.
 */
void tit_take_frame(const tit_view *view, const tit_screen *before, tit_screen *now, uint64_t *last_stamp,
                    tit_boxes *boxes);

uint64_t tit_boxes_area(const tit_boxes *boxes);

#endif
