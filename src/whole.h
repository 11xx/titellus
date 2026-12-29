#ifndef TIT_WHOLE_H
#define TIT_WHOLE_H

#include "frame.h"
#include "pool.h"
#include "regions.h"
#include "view.h"

/*
 * Pictures that are coded in one piece: photographs, maps, icons, and whatever else gets no smaller as a page. A page
 * may be partly clear as well; its alpha is a frame of its own then.
 */

/* Whether alpha is 255 everywhere. */
bool tit_is_opaque(tit_pool *pool, const tit_view *view);

/*
 * Adds the header of the file and its only frame, or the two of an icon that is folded, see folded.h. The region is the
 * whole picture, sorted already. False when memory runs out.
 */
bool tit_add_whole(tit_file *file, tit_pool *pool, const tit_view *view, const tit_region *all, bool has_alpha,
                   bool is_icon);

#endif
