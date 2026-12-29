#ifndef TIT_LEAF_PARTS_H
#define TIT_LEAF_PARTS_H

#include "leaf.h"
#include "dictionary.h"

/* The inside of a leaf, for the two files that gather and write it. */
/* Memory of the leaf that grows, from malloc, which can make large blocks larger without a copy. */
typedef struct tit_room {
    size_t capacity;
    size_t count;
} tit_room;

/* A box of a piece of the leaf that shows some of a glyph. */
typedef struct tit_atom {
    tit_cut cut;
    uint32_t x; /* within the box of the glyph, or in a word */
    uint32_t y;
    bool is_full; /* the columns of the piece hold nothing above it or below */
} tit_atom;

/* A glyph that the leaf has seen, and the atoms that it is put together from from then on. */
typedef struct tit_known_glyph {
    uint64_t hash;
    uint32_t width;
    uint32_t height;
    uint32_t ink; /* all of which its atoms hold */
    uint32_t first; /* of its atoms */
    uint32_t count;
} tit_known_glyph;

/* The places before a column where the same few columns begin, one more than each or 0. */
typedef struct tit_column_link {
    uint32_t before[TIT_REACHES];
    uint32_t piece;
} tit_column_link;

/* See leaf_index.h. */
typedef struct tit_letter_index {
    uint32_t *heads[TIT_REACHES];
    uint32_t bits; /* of the number of slots in each */
    tit_column_link *links; /* for each column of the leaf */
    tit_room link_room;
    size_t letters; /* that are in it */
    uint32_t *lists; /* for each piece, the last list that it is on */
    tit_room list_room;
    uint32_t list; /* the one that is being made, from 1 on */
} tit_letter_index;

struct tit_leaf {
    tit_heap *heap; /* for what is gone after each slice */
    tit_heap *lasting; /* for the set of colours */
    tit_pool *pool; /* of one thread */
    size_t most;
    uint32_t least_rows;
    size_t weight;
    tit_view view; /* of no pixels; it tells their order */
    uint32_t first;
    uint32_t rows;
    tit_step *steps;
    uint32_t *ends;
    tit_room step_room;
    tit_room end_room;
    tit_colours colours;
    tit_step *alpha_steps;
    uint32_t *alpha_ends;
    tit_room alpha_step_room;
    tit_room alpha_end_room;
    bool is_clear;
    tit_words words; /* one for each piece, that holds nothing else */
    tit_room word_room;
    tit_room cell_room;
    tit_room column_room;
    tit_room glyph_room;
    uint32_t *glyph_ends; /* for each piece */
    tit_room glyph_end_room;
    uint32_t *letters; /* the pieces that are no regions */
    tit_room letter_room;
    tit_letter_index index;
    tit_atom *atoms;
    tit_room atom_room;
    tit_known_glyph *known;
    tit_room known_room;
    uint32_t *known_slots; /* one more than their numbers */
    uint32_t known_slot_count;
    tit_matches matches;
    tit_room piece_room;
    tit_room cut_room;
    tit_room place_room;
    uint32_t *slots; /* of the cuts, one more than their numbers */
    uint32_t slot_count;
};

/* Makes room for some items more. Null when memory runs out, which leaves the array as it was. */
void *tit_extend(void *items, tit_room *room, size_t more, size_t item_size);

/* Takes the letters of a slice, unless they need too many patches, which leaves the leaf as it was. */
bool tit_take_letters(tit_leaf *leaf, const tit_slice *slice, bool *fits);
bool tit_take_regions(tit_leaf *leaf, const tit_slice *slice);

#endif
