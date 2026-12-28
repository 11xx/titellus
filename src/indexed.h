#ifndef TIT_INDEXED_H
#define TIT_INDEXED_H

#include "frame.h"
#include "pool.h"
#include "symbols.h"

/*
 * A frame whose pixels are places in one palette. Each pixel is written in a context that tells which of its neighbours
 * are alike and which stand first in the palette, where the ground is. Stretches of rows can belong to classes that
 * have contexts and a part of the palette of their own.
 */
enum {
    TIT_PALETTE_CONTEXTS = 6, /* two for each row of the palette, which are the channels; alpha shares those of blue */
    TIT_PIXEL_KINDS = 32, /* contexts of a class */
    TIT_MAX_CLASSES = 7,
    TIT_MAX_PALETTE = 65536,
    TIT_NARROW_PALETTE = 32768, /* with more colours, places need more than 16 bits with their sign */
};

static const tit_uint_config tit_indexed_config = {.split = 5, .msb = 1, .lsb = 1};

/* Rows up to the next stretch. The last one ends with the frame. */
typedef struct tit_stretch {
    uint32_t end;
    uint32_t pixel_class;
} tit_stretch;

typedef struct tit_indexed {
    tit_frame frame;
    const int16_t *palette; /* first channel first */
    uint32_t colours;
    uint32_t channels;
    uint32_t classes;
    const uint32_t *starts; /* the place of the ground's colour for each class */
    const uint8_t *predictors; /* a tit_predictor for each kind of pixel of each class */
    const uint32_t
        *copied; /* for each class a bit for each kind of pixel that copies hold; null when all guess alike */
    const tit_stretch *stretches; /* null when there is one class */
    tit_symbols *groups; /* the pixels of each group; their counts are added up in counts */
    tit_counts *counts;
} tit_indexed;

static inline uint32_t tit_indexed_contexts(uint32_t classes) {
    return TIT_PALETTE_CONTEXTS + classes * TIT_PIXEL_KINDS + 1U;
}

static inline uint32_t tit_indexed_distances(uint32_t classes) {
    return tit_indexed_contexts(classes) - 1U;
}

/* ground is the place of the ground's colour. */
static inline uint32_t tit_pixel_kind(uint32_t left, uint32_t up, uint32_t up_left, uint32_t up_right,
                                      uint32_t ground) {
    return (uint32_t)(left == up_left) | (uint32_t)(up_left == up) << 1U | (uint32_t)(up == up_right) << 2U |
           (uint32_t)(left == ground) << 3U | (uint32_t)(up == ground) << 4U;
}

/* The frame's sections, all but the patches that the first one may begin with. */
typedef struct tit_indexed_code {
    tit_frame frame;
    tit_bits front;
    tit_bits *sections; /* one for each group where there are more than one */
    uint32_t count;
    bool fits; /* false when readers might not take so many colours or so large a tree; nothing else counts then */
    bool is_wide; /* see tit_file */
} tit_indexed_code;

bool tit_code_indexed(tit_indexed_code *code, tit_pool *pool, const tit_indexed *x);

/* Adds the frame; patches is null when there are none. */
bool tit_add_indexed(tit_file *file, const tit_indexed_code *code, const tit_bits *patches);

#endif
