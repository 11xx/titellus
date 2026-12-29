#ifndef TIT_LAYER_H
#define TIT_LAYER_H

#include "colours.h"
#include "indexed.h"
#include "words.h"

/*
 * The frame that the picture itself is: its ground, and the marks that belong to no taken word. All of it is written
 * as steps, places along a row where the colour changes, so its cost follows their number and not that of the pixels.
 */
/* The rows of a band with all that is to be written. Colours are numbers in the band's own set. */
typedef struct tit_lines {
    uint32_t *ends; /* for each row, the end of its steps, which begin where those of the row above end */
    tit_step *steps;
    size_t capacity;
    uint32_t count;
    tit_colours colours;
} tit_lines;

/* Merges the ground of a band with the marks of words that are not taken. Free the lines when it fails, too. */
bool tit_read_lines(tit_lines *lines, const tit_view *view, const tit_band *band, const tit_words *words);
void tit_free_lines(tit_lines *lines);

/*
 * The palette of a set of colours of a view, first channel first, and the place of each colour in it. Null when memory
 * runs out.
 */
int32_t *tit_lay_out_colours(const tit_colours *colours, const tit_view *view, uint32_t channels, uint32_t *rank);

/* Codes the last frame, to which the patches have yet to be added. With alpha, it comes on top of tit_code_alpha's. */
bool tit_code_layer(tit_indexed_code *code, tit_pool *pool, const tit_view *view, const tit_band *bands,
                    uint32_t band_count, const tit_words *words, bool has_alpha);

#endif
