#ifndef TIT_ALPHA_H
#define TIT_ALPHA_H

#include "steps.h"

/*
 * The alpha of a page, in a frame of its own below the page. Most of it is even, or a shadow that changes in one
 * direction only, which steps say in few numbers.
 */
bool tit_code_alpha(tit_indexed_code *code, tit_pool *pool, const tit_view *view);

/*
 * Lists the places of a row, the first pixel among them, where the alpha changes, and it. At most one for each pixel.
 */
uint32_t tit_find_alpha_steps(const uint8_t *row, uint32_t width, tit_step *to);

#endif
