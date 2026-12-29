#ifndef TIT_RECORD_BOXES_H
#define TIT_RECORD_BOXES_H

#include "titellus.h"
#include "view.h"

/* Finds where a frame of a recording differs from the one before, as a few boxes that do not overlap much. */
enum {
    TIT_MOST_BOXES = 3,
    TIT_BOX_ROOM = 16, /* boxes at once while looking for them */
};

typedef struct tit_boxes {
    titellus_rectangle items[TIT_BOX_ROOM];
    uint32_t count; /* at most TIT_MOST_BOXES in the end */
} tit_boxes;

/* Copies a frame to pixels of four bytes without gaps, the fourth 255. */
void tit_copy_frame(const tit_view *view, uint32_t *to);

/* Compares two such copies. */
void tit_find_boxes(const uint32_t *now, const uint32_t *before, uint32_t width, uint32_t height, tit_boxes *boxes);

uint64_t tit_boxes_area(const tit_boxes *boxes);

#endif
