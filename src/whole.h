#ifndef TIT_WHOLE_H
#define TIT_WHOLE_H

#include "frame.h"
#include "pool.h"
#include "regions.h"
#include "view.h"

/*
 * Pictures without letters on an even ground, which are coded in one piece: photographs, maps, and all that have pixels
 * that are not opaque.
 */
bool tit_is_opaque(tit_pool *pool, const tit_view *view);

/*
 * Adds the header of the file and its only frame. The region is the whole picture, sorted already. False when memory
 * runs out.
 */
bool tit_add_whole(tit_file *file, tit_pool *pool, const tit_view *view, const tit_region *all, bool has_alpha);

#endif
