#ifndef TIT_SLICE_H
#define TIT_SLICE_H

#include "layer.h"
#include "page.h"

/*
 * Some rows of a long page, with all that can be found out about them without the others. One thread does that for a
 * slice, in memory of the slice's own, while others see to the slices around it.
 */
typedef struct tit_slice_region {
    uint32_t x;
    uint32_t y; /* in the slice */
    uint32_t width;
    uint32_t height;
    bool is_map;
    uint32_t spread; /* as in tit_region */
    const uint32_t *cells; /* how its pixels differ from black, row by row */
} tit_slice_region;

/* A glyph, or what a cell of a grid holds, in a word. */
typedef struct tit_sign {
    uint32_t kind;
    uint32_t x; /* of its box, from where the word begins */
    uint32_t y;
} tit_sign;

/* The signs of a word, which others may have just alike. */
typedef struct tit_pattern {
    uint32_t first;
    uint32_t count;
} tit_pattern;

typedef struct tit_use {
    uint32_t pattern;
    uint32_t x; /* of its word, in the slice */
    uint32_t y;
} tit_use;

typedef struct tit_slice {
    tit_heap *heap;
    tit_pool *pool; /* of one thread */
    tit_page page; /* whose view is of the slice alone */
    uint32_t first; /* its first row in the picture */
    uint32_t *first_glyphs; /* of each word, among the glyphs of the page */
    tit_glyph *kinds; /* signs that are alike have one kind; this is where the first of each stands */
    uint32_t kind_count;
    uint32_t *kind_of; /* for each glyph of the page */
    uint32_t first_strip; /* the first word that holds cells of the grid, whose kinds stand behind all others */
    tit_sign *signs;
    uint32_t sign_count;
    tit_pattern *patterns;
    uint32_t pattern_count;
    tit_use *uses; /* all words but regions */
    uint32_t use_count;
    tit_slice_region *regions;
    uint32_t region_count;
    tit_step *steps; /* its ground, with colours as numbers in the set */
    uint32_t *ends; /* for each row, the end of its steps */
    tit_colours colours;
    tit_step *alpha_steps; /* with the alpha itself for a colour, or null */
    uint32_t *alpha_ends;
    bool is_clear; /* some of it is not opaque */
} tit_slice;

/* Asks this function, or none when it is null, now and then whether to stop. False when memory runs out. */
bool tit_open_slice(tit_slice *slice, bool (*cancelled)(void *context), void *context);
void tit_close_slice(tit_slice *slice);

/* Forgets what the slice held and takes these rows, which have to stay until it is forgotten in turn. */
bool tit_read_slice(tit_slice *slice, const tit_view *view, uint32_t first, bool has_alpha);

/* Makes all of a slice that has been read one region, for when its words would be too many. */
bool tit_fill_slice(tit_slice *slice);

#endif
