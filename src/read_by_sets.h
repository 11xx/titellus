#ifndef TIT_READ_BY_SETS_H
#define TIT_READ_BY_SETS_H

#include "read_modular.h"
#include "read_questions.h"

/*
 * Reads rows of planes whose trees were learned from pictures and may ask about anything nearby. See
 * read_leaf_sets.h for how leaves are found.
 */
typedef struct tit_set_reader tit_set_reader;

/*
 * reader stays null when the tree or the codes do not suit. earlier holds planes of the same shape, nearest first, and
 * weighted is null for trees that do without.
 */
titellus_status tit_set_reader_open(tit_guard *guard, const tit_plane *plane, const tit_plane *const *earlier,
                                    uint32_t earlier_count, const tit_coding *coding, const tit_read_tree *tree,
                                    tit_symbols *symbols, tit_in *in, tit_weighted *weighted, tit_set_reader **reader);
void tit_set_reader_close(tit_guard *guard, tit_set_reader *reader);

/* The first column that the reader reads. Those before it have to be there already. */
uint32_t tit_set_reader_start(const tit_set_reader *reader);

/* Reads on in a row. Returns the column where it stopped, which may be the first one. */
uint32_t tit_set_reader_row(tit_set_reader *reader, uint32_t y, int32_t *row);

#endif
