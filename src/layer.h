#ifndef TIT_LAYER_H
#define TIT_LAYER_H

#include "indexed.h"
#include "words.h"

/*
 * The frame that the picture itself is: its ground, and the marks that belong to no taken word. All of it is written
 * as steps, places along a row where the colour changes, so its cost follows their number and not that of the pixels.
 */
/* Codes the last frame, to which the patches have yet to be added. With alpha, it comes on top of tit_code_alpha's. */
bool tit_code_layer(tit_indexed_code *code, tit_pool *pool, const tit_view *view, const tit_band *bands,
                    uint32_t band_count, const tit_words *words, bool has_alpha);

#endif
