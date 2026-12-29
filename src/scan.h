#ifndef TIT_SCAN_H
#define TIT_SCAN_H

#include "view.h"

/*
 * Bit maps of a picture, 64 pixels to a word with the leftmost lowest. The bits behind the end of a row are set, as if
 * the picture were even there, but for the first row, which is not like anything above.
 */
static inline size_t tit_row_words(uint32_t width) {
    return (width + 63U) / 64U;
}

/*
 * For the pixels of a row, whether each is like the one to its left and like the one above it. The first pixel of a
 * row is never like its left, and the first row never like what is above. left_above is like_left of the row above, or
 * null where that is not known yet: what is like the row above need not be compared once more.
 */
void tit_scan_row(const tit_view *v, uint32_t y, const uint64_t *left_above, uint64_t *like_left, uint64_t *like_up);

/* The same in plain C, whatever the processor. */
void tit_scan_row_plain(const tit_view *v, uint32_t y, uint64_t *like_left, uint64_t *like_up);

#endif
