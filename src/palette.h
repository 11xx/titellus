#ifndef TIT_PALETTE_H
#define TIT_PALETTE_H

#include "indexed.h"

/* A palette as the format holds it: the first channel of a stream, with a row for each channel of the pixels. */

/* Adds the part of a tree for the numbers of palettes, which are in the first TIT_PALETTE_CONTEXTS contexts. */
uint16_t tit_add_palette_leaves(tit_tree *tree);

/*
 * Appends the header of a stream whose pixels are places in a palette, and which has the shared tree. With one channel
 * the palette itself holds places in another one.
 */
void tit_put_palette_header(tit_bits *out, uint32_t colours, uint32_t channels);

/* Appends the numbers of a palette; it holds all of its first channel first. False when memory runs out. */
bool tit_push_palette(tit_symbols *s, const int32_t *palette, uint32_t colours, uint32_t channels);

/* The same for a palette of places in another one, in TIT_PLACE_CONTEXTS contexts from this one on. */
enum { TIT_PLACE_CONTEXTS = 4 };
uint16_t tit_add_place_leaves(tit_tree *tree, uint32_t context);
bool tit_push_places(tit_symbols *s, const uint32_t *places, uint32_t count, uint32_t context);

#endif
