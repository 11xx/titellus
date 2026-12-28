#ifndef TIT_MAKE_PLANES_H
#define TIT_MAKE_PLANES_H

#include "make_codes.h"
#include "make_trees.h"
#include "read_weighted.h"

/* Planes of samples written with random transforms, trees and codes, in one stream or in several that share a tree. */
enum {
    MAKE_PLANES = 64,
};

typedef struct make_plane {
    int32_t *data;
    uint32_t width;
    uint32_t height;
    int32_t shift_x;
    int32_t shift_y;
} make_plane;

typedef struct make_planes {
    make_plane items[MAKE_PLANES];
    uint32_t count;
    uint32_t meta; /* palettes, which come first */
} make_planes;

typedef struct make_stream {
    make_planes planes;
    uint32_t number; /* that trees may ask for */
    bool shares_tree;
    bool is_empty; /* no plane has a sample */
    tit_bits front; /* what stands before the tree: weights and transforms */
    tit_weights weights;
    make_numbers numbers;
} make_stream;

make_plane make_plane_new(maker *m, uint32_t width, uint32_t height);
make_plane make_plane_cut(maker *m, const make_plane *from, uint32_t left, uint32_t top, uint32_t width,
                          uint32_t height);

/* Picks weights and up to this many transforms, writes them to the front and does them. */
void make_transforms(maker *m, make_stream *s, uint32_t most);

/* The same with only one plain palette for all planes; false, and nothing done, when there are too many colours. */
bool make_palette(maker *m, make_stream *s);

/* The weights that this library writes, and perhaps a change of colours, before a photograph's samples. */
void make_photo_front(maker *m, make_stream *s, bool may_change_colours);

/* Writes a tree and codes for all of these streams, whose numbers can then be put with the codes. */
void make_put_tree(maker *m, tit_bits *w, make_stream *const *streams, uint32_t count, make_tree_style style,
                   make_codes *codes);

/* Writes a stream; codes are those of the shared tree. */
void make_put_planes(maker *m, tit_bits *w, make_stream *s, const make_codes *codes);

#endif
