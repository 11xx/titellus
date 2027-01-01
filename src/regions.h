#ifndef TIT_REGIONS_H
#define TIT_REGIONS_H

#include "ground.h"
#include "pool.h"

/*
 * Photographs, and whatever else fills a large box with ever new colours. Their pixels are best told apart from the
 * letters early: nothing in them comes twice, and even spots in them are no ground.
 */
enum {
    TIT_REGION_TILE = 16,
};

typedef struct tit_region {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    bool is_map; /* few colours for its size */
    uint32_t spread; /* sixteenths of a pixel that each one stands for, where even parts were left out; or 0 for one */
    float map_cost; /* what it takes as a map, as a share of what it takes as a photograph, about; 0 if not sorted */
} tit_region;

typedef struct tit_regions {
    tit_region *items; /* no two overlap, once each was put there by tit_add_region */
    uint32_t count;
    size_t capacity;
} tit_regions;

/* Finds them from complete maps, and takes their pixels off the ground. False when memory runs out. */
bool tit_find_regions(tit_regions *found, tit_pool *pool, tit_maps *maps, uint32_t width);

/* Adds one that was found in another way, together with those that it overlaps, and takes its pixels off the ground. */
bool tit_add_region(tit_regions *found, tit_maps *maps, tit_region box);

/* Finds out from a sample of its pixels whether a region is a map. False when memory runs out. */
bool tit_sort_region(tit_region *r, const tit_view *view);

/* What a region takes in one piece, as a sample of its rows tells. */
typedef struct tit_estimate {
    float bytes; /* about */
    float uneven; /* the share of its pixels that are unlike the one to the left or the one above */
    float repeats; /* uneven pixels for each of their colours, or 0 for greys, which are few in photographs too */
} tit_estimate;

/* Sorts a region by a sample that is not cut short, and estimates it. False when memory runs out. */
bool tit_estimate_region(tit_region *r, const tit_view *view, tit_estimate *estimate);

/* The same as tit_sort_region for all that are not sorted yet, or have grown since. */
bool tit_sort_regions(tit_regions *regions, tit_pool *pool, const tit_view *view);

/*
 * Finds out whether a picture with alpha is an icon and no page: a good part of it is clear, and hardly any stretches
 * of uneven pixels come again, as those of letters do. False when memory runs out.
 */
bool tit_is_icon(tit_pool *pool, const tit_view *view, bool *is_icon);

/*
 * Finds out whether most stretches of uneven pixels come again, as in tiles and patterns, which a page copies. Strips
 * too narrow to tell may, too. False when memory runs out.
 */
bool tit_repeats_itself(tit_pool *pool, const tit_view *view, bool *repeats);

/* Finds out from a few rows whether a photograph fills the picture beyond doubt. False when memory runs out. */
bool tit_is_all_photo(const tit_view *view, bool *is_photo);

#endif
