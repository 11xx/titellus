#ifndef TIT_SHEET_H
#define TIT_SHEET_H

#include "indexed.h"
#include "match.h"
#include "patches.h"

/*
 * The sheets that patches are cut from, one for each kind of piece: all pieces side by side, coded as a frame that is
 * never shown.
 */
enum {
    TIT_LETTER_WIDTH = 256,
    TIT_PHOTO_WIDTH = 1024, /* or that of the widest photograph */
    TIT_LETTER_GROUP = 128, /* for higher sheets, whose groups are written and read side by side */
};

/*
 * Adds the frames to the file, and appends the boxes cut from them and where they go to patches. The matcher has found
 * the pieces and puts the words together from them here; it is null when that has been done.
 */
bool tit_add_sheets(tit_file *file, tit_bits *patches, tit_pool *pool, const tit_words *words, tit_matches *matches,
                    tit_matcher *matcher, bool has_alpha);

/* Whether readers take as many patches, which they allow by the pixels of the frame. */
bool tit_fits_patches(const tit_view *view, uint32_t patches, uint32_t places);

#endif
