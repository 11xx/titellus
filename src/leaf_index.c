#include "leaf_index.h"

#include <stdlib.h>
#include <string.h>

#include "dictionary.h"
#include "slots.h"

enum {
    FIRST_BITS = 12, /* of the number of slots */
    TRIES = 16, /* places that are looked at for each few columns, */
    MOST_ALIKE = 4, /* and those among them that are taken */
};

static uint32_t slot_of(const tit_letter_index *x, uint64_t key) {
    return tit_slot(key, 64U - x->bits);
}

/* Links the columns of a piece from its last one on, for which the ones behind each have to be known. */
static void link_piece(tit_leaf *l, uint32_t piece) {
    tit_letter_index *x = &l->index;
    const tit_word *w = &l->words.words[piece];
    const tit_column *columns = l->words.columns + w->columns;
    uint32_t inked = 0;
    for (uint32_t i = w->width; i-- > 0U;) {
        const uint32_t at = w->columns + i;
        x->links[at] = (tit_column_link){.piece = piece};
        inked = (columns[i].end != 0U) ? inked + 1U : 0U;
        const tit_reach_keys keys = tit_find_keys(columns + i, inked);
        for (uint32_t r = 0; r < TIT_REACHES; ++r) {
            if (keys.has[r]) {
                uint32_t *head = &x->heads[r][slot_of(x, keys.of[r])];
                x->links[at].before[r] = *head;
                *head = at + 1U;
            }
        }
    }
}

static bool enlarge(tit_letter_index *x, size_t columns) {
    uint32_t bits = (x->bits == 0U) ? FIRST_BITS : x->bits;
    while (((size_t)1 << bits) < columns) {
        bits += 1U;
    }
    for (uint32_t r = 0; r < TIT_REACHES; ++r) {
        free(x->heads[r]);
        x->heads[r] = calloc((size_t)1 << bits, sizeof *x->heads[r]);
    }
    x->bits = bits;
    return x->heads[TIT_FAR] != NULL && x->heads[TIT_NEAR] != NULL;
}

bool tit_index_pieces(tit_leaf *l) {
    tit_letter_index *x = &l->index;
    const size_t columns = l->column_room.count;
    tit_column_link *links = tit_extend(x->links, &x->link_room, columns - x->link_room.count, sizeof *links);
    if (links == NULL) {
        return false;
    }
    x->links = links;
    x->link_room.count = columns;
    const size_t listed = x->list_room.count;
    uint32_t *lists = tit_extend(x->lists, &x->list_room, l->piece_room.count - listed, sizeof *lists);
    if (lists == NULL) {
        return false;
    }
    memset(lists + listed, 0, (l->piece_room.count - listed) * sizeof *lists);
    x->lists = lists;
    x->list_room.count = l->piece_room.count;
    if (x->bits == 0U || columns > (size_t)1 << x->bits) {
        if (!enlarge(x, 2U * columns)) {
            return false;
        }
        x->letters = 0;
    }
    for (; x->letters < l->letter_room.count; ++x->letters) {
        link_piece(l, l->letters[x->letters]);
    }
    return true;
}

static bool are_alike(const tit_column *a, const tit_column *b, uint32_t count) {
    bool same = true;
    for (uint32_t i = 0; i < count; ++i) {
        same = same && a[i].hash == b[i].hash;
    }
    return same;
}

void tit_list_piece(tit_leaf *l, uint32_t piece, uint32_t *pieces, uint32_t *count) {
    if (l->index.lists[piece] != l->index.list) {
        l->index.lists[piece] = l->index.list;
        pieces[(*count)++] = piece;
    }
}

void tit_find_alike(tit_leaf *l, const tit_column *columns, uint32_t width, uint32_t *pieces, uint32_t *count) {
    static const uint32_t lengths[TIT_REACHES] = {[TIT_FAR] = TIT_LONG, [TIT_NEAR] = TIT_QUAD};
    const tit_letter_index *x = &l->index;
    for (uint32_t i = 0; i + TIT_QUAD <= width; ++i) {
        const tit_reach_keys keys = tit_find_keys(columns + i, width - i);
        uint32_t found = 0;
        for (uint32_t r = 0; r < TIT_REACHES && found == 0U; ++r) {
            uint32_t next = keys.has[r] ? x->heads[r][slot_of(x, keys.of[r])] : 0U;
            for (uint32_t tries = TRIES; next != 0U && tries > 0U && found < MOST_ALIKE; --tries) {
                const tit_column_link *link = &x->links[next - 1U];
                const tit_word *w = &l->words.words[link->piece];
                const uint32_t left = w->columns + w->width - (next - 1U);
                if (left >= lengths[r] && are_alike(columns + i, l->words.columns + next - 1U, lengths[r])) {
                    found += 1U;
                    tit_list_piece(l, link->piece, pieces, count);
                }
                next = link->before[r];
            }
        }
    }
}

void tit_start_list(tit_leaf *l) {
    l->index.list += 1U;
}

void tit_forget_index(tit_leaf *l) {
    tit_letter_index *x = &l->index;
    for (uint32_t r = 0; r < TIT_REACHES && x->bits != 0U; ++r) {
        memset(x->heads[r], 0, ((size_t)1 << x->bits) * sizeof *x->heads[r]);
    }
    x->link_room.count = 0;
    x->list_room.count = 0;
    x->letters = 0;
    x->list = 0;
}

void tit_free_index(tit_leaf *l) {
    for (uint32_t r = 0; r < TIT_REACHES; ++r) {
        free(l->index.heads[r]);
    }
    free(l->index.links);
    free(l->index.lists);
}
