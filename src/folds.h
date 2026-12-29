#ifndef TIT_FOLDS_H
#define TIT_FOLDS_H

#include "regions.h"

/*
 * Regions with much that is even in them, as diagrams have between their lines, are cut into strips of what is busy,
 * and all else becomes ground. The strips fill a sheet that is far smaller than the region was.
 */
enum {
    TIT_FOLD_WIDTH = 1024, /* of a shelf that the strips fill one after the other, cut where it ends */
};

bool tit_fold_regions(tit_regions *regions, const tit_maps *maps);

#endif
