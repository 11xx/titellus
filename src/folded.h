#ifndef TIT_FOLDED_H
#define TIT_FOLDED_H

#include "frame.h"
#include "photo.h"
#include "pool.h"
#include "view.h"

/*
 * Pictures that are partly clear, as icons are, with a sheet for what is busy in them: strips of it are put onto a
 * ground of steps, colours and alpha at once.
 */

/*
 * Adds both frames of a picture whose pixels are the caller's own. Where too little is even, nothing is added and fits
 * becomes false. False when memory runs out.
 */
bool tit_add_folded(tit_file *file, tit_pool *pool, const tit_view *view, tit_photo_pace pace, bool *fits);

#endif
