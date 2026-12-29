#ifndef TIT_RECORD_GLYPHS_H
#define TIT_RECORD_GLYPHS_H

#include "record_moves.h"
#include "titellus.h"

/*
 * A book of the letters and other small shapes on the picture that players keep, by which new text is put together from
 * what is there already. A shape is a word, or a letter in it: pixels that stand out from a ground of one colour.
 */
typedef struct tit_glyph_book tit_glyph_book;

/* Null when memory runs out. */
tit_glyph_book *tit_glyph_book_open(uint32_t width, uint32_t height);
void tit_glyph_book_close(tit_glyph_book *book);

/* Says that another picture is kept, of which nothing is known. */
void tit_glyph_book_forget(tit_glyph_book *book);

/*
 * Finds shapes on parts of a picture that are on the saved one too, and appends them to the moves, cut off at the
 * bounds. What the moves cover already is left alone. False when memory runs out.
 */
bool tit_find_glyphs(tit_glyph_book *book, const uint32_t *now, const uint32_t *saved, const titellus_rectangle *parts,
                     uint32_t count, titellus_rectangle bounds, tit_moves *moves);

/*
 * Says that the picture that was asked about last, put together from these moves, is kept from now on. The first so
 * many of them are those that shapes can move along with.
 */
void tit_glyph_book_advance(tit_glyph_book *book, const tit_moves *moves, uint32_t count);

#endif
