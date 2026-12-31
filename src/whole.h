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

/* How to write a picture in one piece. */
typedef enum tit_whole_way {
    TIT_WHOLE_BY_COST, /* as a drawing or a photograph, whatever suits what the region costs as a map, */
    TIT_WHOLE_BOTH, /* as both whatever it costs, of which the smaller one is kept, */
    TIT_WHOLE_ICON, /* or folded, if it costs so much that it is shaded, and by its cost if not, */
    TIT_WHOLE_FRAME, /* or by its cost and in a hurry, for a recording */
} tit_whole_way;

/*
 * Adds the header of the file and its only frame, or the two of an icon that is folded, see folded.h. The region is the
 * whole picture, sorted already. False when memory runs out.
 */
bool tit_add_whole(tit_file *file, tit_pool *pool, const tit_view *view, const tit_region *all, bool has_alpha,
                   tit_whole_way way);

#endif
