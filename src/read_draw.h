#ifndef TIT_READ_DRAW_H
#define TIT_READ_DRAW_H

#include "pool.h"
#include "read_frame.h"
#include "read_output.h"

/* The frames of a file, of which the last one shows the picture, on top of those that it is made from. */
typedef struct tit_drawing {
    tit_frame_context context;
    tit_picture_header picture;
    tit_read_frame *frames;
    uint32_t count;
    uint32_t capacity;
    tit_heap *heap; /* or null while malloc has been good enough */
    size_t heap_size; /* that it may have at most */
    tit_pool *pool; /* or null while one thread has been enough */
    uint32_t threads; /* that may be started, by which the work is cut */
    bool is_alone; /* one thread does all of it after all */
    bool is_tight; /* memory may run out, so what depends on the order of the work is done in a fixed one */
    bool is_cut; /* the file ends before its last frame does */
} tit_drawing;

/* Makes the heap. Without memory for it all goes on as before. */
void tit_drawing_open_heap(tit_drawing *drawing);

/*
 * Goes on with one thread. The work stays cut as it was, so that this needs no more memory than several threads that
 * happen to work one after the other in the same order.
 */
void tit_drawing_stop_threads(tit_drawing *drawing);

/* Draws a part of the picture. Of a frame that can be read in parts, only the groups that it depends on are read. */
titellus_status tit_draw(tit_drawing *drawing, const tit_output *output);

#endif
