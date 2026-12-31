#ifndef TIT_LEARNED_H
#define TIT_LEARNED_H

#include "frame.h"
#include "pool.h"
#include "view.h"

/*
 * Small pictures, with a tree that is grown from their own pixels. This takes about six times as long as the
 * other ways, whose questions suit screens and not what is in icons and logos.
 */

/* Whether a picture is so small that this takes some thirty milliseconds at most, and most often a few. */
bool tit_is_for_learning(uint32_t width, uint32_t height);

/*
 * Adds the only frame of such a picture. Its view belongs to the caller. repeats says whether so much of the picture
 * comes again that a way with copies may take less. False when memory runs out.
 */
bool tit_add_learned(tit_file *file, tit_pool *pool, const tit_view *view, const tit_frame *frame, bool *repeats);

#endif
