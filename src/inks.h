#ifndef TIT_INKS_H
#define TIT_INKS_H

#include "indexed.h"
#include "pieces.h"

enum { TIT_CLASS_ROOM = 8 }; /* TIT_MAX_CLASSES, and a little more to fill vectors */

/*
 * The colours of the pieces that go to the sheet of letters. Each piece belongs to a class of pieces with much the same
 * colours, as they are when they are written in one colour on one ground.
 */
typedef struct tit_inks {
    uint32_t classes;
    uint32_t *uses; /* for each colour, how often each class has it, with room for TIT_CLASS_ROOM */
} tit_inks;

/* The parts of a palette, one for each class. */
typedef struct tit_ink_palette {
    int32_t *values; /* first channel first */
    uint32_t count;
    uint32_t starts[TIT_MAX_CLASSES]; /* where each class has the ground */
    uint32_t *places; /* for each class, that of every colour */
} tit_ink_palette;

/* The functions below return false when memory runs out; what they filled has to be freed all the same. */

/* Puts the pieces that are still of this kind into at most so many classes, which are numbered without gaps. */
bool tit_class_inks(tit_inks *inks, const tit_pieces *pieces, tit_matches *matches, tit_sheet_kind kind, uint32_t most);
bool tit_lay_out_inks(tit_ink_palette *palette, tit_pool *pool, const tit_inks *inks, const tit_pieces *pieces,
                      const tit_frame *frame);
void tit_free_inks(tit_inks *inks);
void tit_free_ink_palette(tit_ink_palette *palette);

#endif
