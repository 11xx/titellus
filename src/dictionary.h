#ifndef TIT_DICTIONARY_H
#define TIT_DICTIONARY_H

#include <stdatomic.h>

#include "match.h"

/*
 * The glyphs of a picture without their repetitions, and for each word with new ones a cheap way to write it from new
 * columns and from stretches of what the dictionary holds. Not all ways are tried.
 */
enum {
    TIT_COLUMN_BITS = 2, /* costs are in bits, as the tables of places and the sheet come out on average */
    TIT_INK_BITS = 3,
    TIT_NEW_CUT_BITS = 46,
    TIT_USED_CUT_BITS = 15,
    TIT_PART_BITS = 34, /* of a part of a glyph, which may have been used before or not */
    TIT_QUAD = 3, /* columns that have to agree before a match inside a glyph is looked at */
    TIT_LONG = 2 * TIT_QUAD, /* that are looked for first, because few places share so many */
    TIT_TRIES = 8, /* for each of the two */
    TIT_LONG_TRIES = 64,
    TIT_GLYPHS_AT_ONCE = 64,
};

#define TIT_NONE UINT32_MAX

/*
 * Every glyph that comes for the first time is an entry of the dictionary, in the order of reading. Its columns are
 * counted through all entries. Where hashes were equal by chance, one of the glyphs has an entry each time it comes.
 */
typedef struct tit_entry {
    uint32_t glyph;
    uint32_t start; /* of its columns */
} tit_entry;

/* A stretch of a word: new columns, which become a piece, or a stretch of the dictionary's. */
typedef struct tit_segment {
    uint32_t word;
    uint32_t x;
    uint32_t width;
    uint32_t source; /* the first column in the dictionary, or TIT_NONE */
} tit_segment;

/* The words of some glyphs that follow each other, and the segments of those among them that have new glyphs. */
typedef struct tit_batch {
    uint32_t first;
    uint32_t end;
    tit_segment *segments;
    size_t capacity;
    uint32_t count;
} tit_batch;

/* The cheapest way to have written the columns of a word up to one of them. */
typedef struct tit_step_back {
    uint32_t cost;
    uint32_t from; /* the column where the last step began, itself if there was none */
    uint32_t source; /* the first column of the match, or TIT_NONE for new columns */
} tit_step_back;

/*
 * Columns of glyphs or pieces, one behind the other, and for each place the last one before it where probably the same
 * TIT_QUAD or TIT_LONG columns begin. Places in heads and before are one more than they are, or 0.
 */
typedef enum tit_reach {
    TIT_FAR,
    TIT_NEAR,
} tit_reach;

enum {
    TIT_REACHES = TIT_NEAR + 1,
};

typedef struct tit_chains {
    uint64_t *hashes; /* of the columns */
    uint32_t *before[TIT_REACHES];
    uint32_t *heads[TIT_REACHES];
    uint32_t shift;
    uint32_t count; /* of columns so far */
} tit_chains;

/* The keys of the columns that begin at one; has tells which of them there are. */
typedef struct tit_reach_keys {
    uint64_t of[TIT_REACHES];
    bool has[TIT_REACHES];
} tit_reach_keys;

typedef struct tit_dictionary {
    const tit_words *words;
    uint32_t *entry_of; /* of each glyph */
    tit_entry *entries;
    uint32_t entry_count;
    uint32_t *owners; /* the entry of each column of the dictionary */
    tit_chains chains; /* of these columns */
    tit_batch *batches;
    uint32_t batch_count;
    _Atomic bool has_lies; /* glyphs with equal hashes that are not alike */
    _Atomic bool failed;
} tit_dictionary;

/* False when memory runs out; free it all the same. */
bool tit_make_dictionary(tit_dictionary *d, tit_pool *pool, const tit_words *words);
void tit_free_dictionary(tit_dictionary *d);

/* What the search for matches on the sheet needs too. */
const tit_column *tit_glyph_columns(const tit_words *words, const tit_glyph *g);

/* The rows that these columns use. */
void tit_find_column_rows(const tit_column *columns, uint32_t count, uint32_t *top, uint32_t *end);

/* False when memory runs out; free them all the same. */
bool tit_open_chains(tit_chains *c, size_t columns);
void tit_free_chains(tit_chains *c);

/* Adds some columns side by side, in which blank ones may be. */
void tit_add_columns(tit_chains *c, const tit_column *columns, uint32_t count);
tit_reach_keys tit_find_keys(const tit_column *columns, uint32_t count);
uint32_t tit_match_length(const tit_column *a, const tit_column *b, uint32_t limit);
/* The columns behind one in the dictionary, up to the end of its entry. */
typedef struct tit_columns_view {
    const tit_column *columns;
    const uint32_t *cells; /* above them, in the first row of the word */
    uint32_t stride;
    uint32_t count;
} tit_columns_view;

/* Whether boxes of the same size hold the same cells. */
bool tit_same_box(const uint32_t *a, uint32_t stride_a, const uint32_t *b, uint32_t stride_b, uint32_t width,
                  uint32_t height);

/* Whether the cells of a stretch of a word are those of as many columns elsewhere. */
bool tit_same_part(const tit_words *words, const tit_word *w, uint32_t x, const tit_columns_view *from,
                   uint32_t length);

/* Takes a way to get to a column if it is cheaper than the one known. */
void tit_offer(tit_step_back *step, uint32_t cost, uint32_t from, uint32_t source);

/* The glyph behind the last one of this glyph's word, and whether any from this one on is new. */
uint32_t tit_word_end(const tit_dictionary *d, uint32_t glyph, bool *has_new);
bool tit_is_new_glyph(const tit_dictionary *d, uint32_t glyph);

#endif
