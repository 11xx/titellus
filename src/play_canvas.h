#ifndef TIT_PLAY_CANVAS_H
#define TIT_PLAY_CANVAS_H

#include "read_draw.h"

/*
 * The pictures that a player has at hand: one for each slot of the format, and the one that was shown last. They are
 * finished pixels in the layout of the caller. That is exact as long as frames only replace pixels of others, or are
 * added to them without leaving the range of a sample, which is all that a player supports. Sheets are kept as they are
 * coded instead.
 */
enum {
    TIT_CANVASES = TIT_SLOTS + 2, /* and one to draw on */
    TIT_NO_CANVAS = -1,
};

typedef enum tit_slot_kind {
    TIT_SLOT_EMPTY = 0,
    TIT_SLOT_SHEET,
    TIT_SLOT_CANVAS,
} tit_slot_kind;

typedef struct tit_slot {
    tit_slot_kind kind;
    int32_t canvas;
    bool is_early; /* kept as it was coded, so that patches can be cut from it and no frame lies on it */
    bool is_sorted; /* whether a sheet is flat is known */
    bool is_flat; /* all samples of the sheet are flat_value */
    int32_t flat_value;
} tit_slot;

typedef struct tit_canvas {
    uint8_t *pixels; /* rows without gaps; or null */
    bool follows; /* it is what was shown last but for the changed area */
    tit_area changed;
} tit_canvas;

typedef struct tit_stage {
    tit_drawing drawing; /* the frames in it are the sheets by their slots, and then the one that is drawn */
    tit_read_frame frames[TIT_SLOTS + 1];
    titellus_layout layout;
    tit_slot slots[TIT_SLOTS];
    tit_canvas canvases[TIT_CANVASES];
    int32_t shown; /* or TIT_NO_CANVAS */
    int32_t drawn; /* the last one that was drawn on */
    bool is_partial; /* empty slots may have held something before */
    uint8_t *differences; /* the last frame that was added to another, with room for all of the picture; or null */
} tit_stage;

/* Forgets all pictures, and gives their memory back where it may run out. */
void tit_stage_clear(tit_stage *stage);
void tit_stage_close(tit_stage *stage);

/*
 * Puts a frame where it belongs, a sheet in its slot or the picture after any other on a canvas, and takes over its
 * header. The guard has to be started.
 */
titellus_status tit_stage_put(tit_stage *stage, tit_frame_header *header);

/* Shows what was drawn last: gives the area that differs from what was shown before, and copies it. */
titellus_status tit_stage_show(tit_stage *stage, uint8_t *pixels, size_t stride, tit_area *changed);

/* Drops what was shown, so that the next one counts as changed everywhere. */
void tit_stage_forget_shown(tit_stage *stage);

#endif
