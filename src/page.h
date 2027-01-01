#ifndef TIT_PAGE_H
#define TIT_PAGE_H

#include <stdatomic.h>

#include "grid.h"
#include "words.h"

/*
 * What is found on a picture: its ground, the regions and words that stand on it, and the grid that these may keep to.
 */
enum {
    TIT_PAGE_BAND = 128, /* rows */
};

typedef struct tit_page {
    tit_pool *pool; /* this and the next two are set by the caller */
    tit_view view;
    bool is_translucent; /* the picture has alpha, which is told by the view no more */
    tit_maps maps;
    tit_grid grid;
    tit_regions regions;
    tit_band *bands;
    uint32_t band_count;
    tit_words words; /* none when the page is filled */
    bool is_ruled; /* and all of it ground */
    _Atomic bool failed;
} tit_page;

/* False when memory runs out; free the page all the same. */
bool tit_read_page(tit_page *page, bool may_have_grid);

/* Whether a single region covers the picture, but for a margin so narrow that it is not worth frames of its own. */
bool tit_page_is_filled(const tit_page *page);
void tit_free_page(tit_page *page);

#endif
