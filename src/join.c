#include "join.h"

#include <string.h>

#include "memory.h"
#include "slots.h"
#include "sort.h"

enum {
    USE_BITS = 14, /* that one more place of a cut takes, about, */
    SOURCE_BITS = 36, /* and a cut besides; an empty pixel on the sheet costs one at most */
    MAX_GAP = 24, /* columns between letters that follow each other */
    MAX_HEIGHT = 64, /* of a row */
    MOST_GAIN = (1 << 16) - 1, /* that pairs are told apart by */
    LINE = 8, /* rows of the page that are looked at together */
    ROUNDS = 2, /* each of which can double the letters in a cut */
    MOST_PLACES = 1 << 23, /* so that the table of pairs has free slots */
};

#define NONE UINT32_MAX

/* What a cut shows of a row of pieces. */
typedef struct reach {
    uint32_t first; /* the piece that it begins in */
    uint32_t last;
    bool begins; /* with the first column of that piece */
    bool ends; /* with the last column of the other */
    bool has_changed; /* in this round, so that its uses are not those that were counted */
} reach;

/* A cut that follows another one at this distance. */
typedef struct pair {
    uint32_t left;
    uint32_t right;
    int32_t x;
    int32_t y;
    uint32_t count;
    uint32_t both; /* the cut that shows them together, or NONE */
} pair;

/* A piece in its row. The box is that of the whole row and kept for its head alone. */
typedef struct link {
    uint32_t head;
    uint32_t next;
    bool has_before;
    int32_t x; /* from the corner of the head */
    int32_t y;
    int32_t box_top;
    int32_t box_bottom;
    int32_t box_width;
} link;

typedef struct joiner {
    tit_joined *to;
    const tit_piece *pieces;
    size_t cut_capacity;
    size_t reach_capacity;
    reach *reaches; /* of each cut */
    link *links; /* of each piece */
    uint32_t *behind; /* for each place, the one to the right of it, or NONE */
    uint32_t *pair_of; /* for each place that has one behind it, or NONE */
    pair *pairs;
    uint32_t pair_count;
    uint32_t *slots; /* one more than the number of a pair, or 0 */
    uint32_t shift;
} joiner;

/* Finds for each letter the next one on its line. */
static bool find_behind(joiner *w) {
    const tit_joined *j = w->to;
    uint32_t count = 0;
    uint32_t bottom = 0;
    uint32_t right = 1;
    uint64_t *keys = tit_new((2U * (size_t)j->place_count + 1U) * sizeof *keys);
    for (uint32_t i = 0; keys != NULL && i < j->place_count; ++i) {
        const tit_place *p = &j->places[i];
        const tit_cut *cut = &j->cuts[p->cut];
        w->behind[i] = NONE;
        if (w->pieces[cut->piece].sheet == TIT_LETTERS) {
            keys[count++] = (uint64_t)p->x << 32U | i;
            right |= p->x;
            bottom = (p->y + cut->height > bottom) ? p->y + cut->height : bottom;
        }
    }
    const size_t lines = (size_t)bottom / LINE + 1U;
    uint32_t *last = tit_new(lines * sizeof *last); /* the one furthest to the right so far on each line */
    if (keys == NULL || last == NULL) {
        tit_drop(keys);
        tit_drop(last);
        return false;
    }
    memset(last, UINT8_MAX, lines * sizeof *last);
    tit_sort_keys(keys, keys + j->place_count, count, 32U, 64U - (uint32_t)__builtin_clz(right));
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = (uint32_t)keys[k];
        const tit_place *p = &j->places[i];
        bool is_behind = false;
        for (uint32_t line = p->y / LINE; line <= (p->y + j->cuts[p->cut].height - 1U) / LINE; ++line) {
            const uint32_t before = last[line];
            last[line] = i;
            if (is_behind || before == NONE || w->behind[before] != NONE) {
                continue;
            }
            const uint32_t end = j->places[before].x + j->cuts[j->places[before].cut].width;
            if (p->x >= end && p->x - end <= MAX_GAP) {
                w->behind[before] = i;
                is_behind = true;
            }
        }
    }
    tit_drop(keys);
    tit_drop(last);
    return true;
}

/* The pair that two places are, which is new or known. */
static uint32_t find_pair(joiner *w, const tit_place *left, const tit_place *right) {
    const pair new = {
        .left = left->cut,
        .right = right->cut,
        .x = (int32_t)(right->x - left->x),
        .y = (int32_t)(right->y - left->y),
        .both = NONE,
    };
    const uint32_t mask = (uint32_t)((UINT64_C(1) << (64U - w->shift)) - 1U);
    const uint64_t distance = (uint64_t)(uint32_t)(new.x * 1024 + new.y) << 20U;
    uint32_t at = tit_slot(((uint64_t)new.left << 32U | new.right) ^ distance, w->shift);
    for (; w->slots[at] != 0U; at = (at + 1U) & mask) {
        const pair *p = &w->pairs[w->slots[at] - 1U];
        if (p->left == new.left && p->right == new.right && p->x == new.x && p->y == new.y) {
            return w->slots[at] - 1U;
        }
    }
    w->pairs[w->pair_count] = new;
    w->slots[at] = ++w->pair_count;
    return w->pair_count - 1U;
}

/* Counts the pairs whose pieces can be joined, or are. */
static void count_pairs(joiner *w) {
    const tit_joined *j = w->to;
    memset(w->slots, 0, ((size_t)1 << (64U - w->shift)) * sizeof *w->slots);
    w->pair_count = 0;
    for (uint32_t i = 0; i < j->place_count; ++i) {
        const uint32_t behind = w->behind[i];
        w->pair_of[i] = NONE;
        if (j->places[i].cut != NONE && behind != NONE && j->places[i].cut != j->places[behind].cut &&
            w->reaches[j->places[i].cut].ends && w->reaches[j->places[behind].cut].begins) {
            w->pair_of[i] = find_pair(w, &j->places[i], &j->places[behind]);
            w->pairs[w->pair_of[i]].count += 1U;
        }
    }
}

/* The bits that a cut for both saves: a place each time, and the cuts themselves that are needed no more. */
static int64_t gain_of(const joiner *w, const pair *p) {
    const uint32_t gone = (uint32_t)(w->to->cuts[p->left].uses == p->count) + (w->to->cuts[p->right].uses == p->count);
    return (int64_t)p->count * USE_BITS + ((int64_t)gone - 1) * SOURCE_BITS;
}

static int64_t area_of(const link *head) {
    return (int64_t)head->box_width * (head->box_bottom - head->box_top);
}

/*
 * Joins the rows of a pair's pieces, unless they are joined so already. False when they cannot be or it does not pay.
 */
static bool join_rows(joiner *w, const pair *p, int64_t gain) {
    const tit_cut *left = &w->to->cuts[p->left];
    const tit_cut *right = &w->to->cuts[p->right];
    const uint32_t end = w->reaches[p->left].last;
    const uint32_t start = w->reaches[p->right].first;
    link *links = w->links;
    /* How far the second row has to move to stand as it does on the page. */
    const int32_t x = links[left->piece].x + (int32_t)left->x + p->x - links[right->piece].x - (int32_t)right->x;
    const int32_t y = links[left->piece].y + (int32_t)left->y + p->y - links[right->piece].y - (int32_t)right->y;
    link *head = &links[links[end].head];
    const link *other = &links[links[start].head];
    if (head == other) {
        return links[end].next == start && x == 0 && y == 0;
    }
    if (links[end].next != NONE || links[start].has_before || x < head->box_width ||
        w->pieces[end].pixel_class != w->pieces[start].pixel_class) {
        return false;
    }
    link box = *head;
    box.box_top = (other->box_top + y < head->box_top) ? other->box_top + y : head->box_top;
    box.box_bottom = (other->box_bottom + y > head->box_bottom) ? other->box_bottom + y : head->box_bottom;
    box.box_width = x + other->box_width;
    const int64_t empty = area_of(&box) - area_of(head) - area_of(other);
    if (box.box_width > TIT_MAX_PIECE_WIDTH || box.box_bottom - box.box_top > MAX_HEIGHT || empty >= gain) {
        return false;
    }
    *head = box;
    links[end].next = start;
    links[start].has_before = true;
    for (uint32_t i = start; i != NONE; i = links[i].next) {
        links[i].head = links[end].head;
        links[i].x += x;
        links[i].y += y;
    }
    return true;
}

/* Adds the cut that shows both of a pair. */
static bool add_cut(joiner *w, pair *p) {
    tit_joined *j = w->to;
    const uint32_t number = j->cut_count;
    tit_cut *cuts = tit_grow(j->cuts, &w->cut_capacity, number + 1U, sizeof *cuts);
    j->cuts = (cuts != NULL) ? cuts : j->cuts;
    reach *reaches = tit_grow(w->reaches, &w->reach_capacity, number + 1U, sizeof *reaches);
    w->reaches = (reaches != NULL) ? reaches : w->reaches;
    if (cuts == NULL || reaches == NULL) {
        return false;
    }
    const tit_cut left = cuts[p->left];
    const int32_t top = (p->y < 0) ? p->y : 0;
    const int32_t right_end = p->y + (int32_t)cuts[p->right].height;
    const int32_t bottom = (right_end > (int32_t)left.height) ? right_end : (int32_t)left.height;
    cuts[number] = (tit_cut){
        .piece = left.piece,
        .x = left.x,
        .y = left.y + (uint32_t)top,
        .width = (uint32_t)p->x + cuts[p->right].width,
        .height = (uint32_t)(bottom - top),
    };
    reaches[number] = (reach){
        .first = reaches[p->left].first,
        .last = reaches[p->right].last,
        .begins = reaches[p->left].begins,
        .ends = reaches[p->right].ends,
    };
    reaches[p->left].has_changed = true;
    reaches[p->right].has_changed = true;
    p->both = number;
    j->cut_count += 1U;
    return true;
}

/* Puts one place where there were two. */
static void join_places(joiner *w) {
    tit_joined *j = w->to;
    for (uint32_t i = 0; i < j->place_count; ++i) {
        const pair *p = (w->pair_of[i] != NONE) ? &w->pairs[w->pair_of[i]] : NULL;
        if (p == NULL || p->both == NONE) {
            continue;
        }
        const uint32_t behind = w->behind[i];
        j->places[i].cut = p->both;
        j->places[i].y += (uint32_t)((p->y < 0) ? p->y : 0);
        j->places[behind].cut = NONE;
        w->behind[i] = w->behind[behind];
        j->cuts[p->left].uses -= 1U;
        j->cuts[p->right].uses -= 1U;
        j->cuts[p->both].uses += 1U;
    }
}

/* Joins pairs, those first that save most. A cut can be in one of them at a time. */
static bool join_pairs(joiner *w, bool *has_joined) {
    *has_joined = false;
    count_pairs(w);
    uint64_t *keys = tit_new((2U * (size_t)w->pair_count + 1U) * sizeof *keys);
    uint32_t count = 0;
    for (uint32_t i = 0; keys != NULL && i < w->pair_count; ++i) {
        const int64_t gain = gain_of(w, &w->pairs[i]);
        if (gain > 0) {
            keys[count++] = (uint64_t)(MOST_GAIN - ((gain < MOST_GAIN) ? gain : MOST_GAIN)) << 32U | i;
        }
    }
    if (keys == NULL) {
        return false;
    }
    tit_sort_keys(keys, keys + w->pair_count, count, 32U, 48U);
    for (uint32_t i = 0; i < w->to->cut_count; ++i) {
        w->reaches[i].has_changed = false;
    }
    bool ok = true;
    for (uint32_t k = 0; ok && k < count; ++k) {
        pair *p = &w->pairs[(uint32_t)keys[k]];
        if (!w->reaches[p->left].has_changed && !w->reaches[p->right].has_changed && join_rows(w, p, gain_of(w, p))) {
            ok = add_cut(w, p);
            *has_joined = true;
        }
    }
    tit_drop(keys);
    if (ok && *has_joined) {
        join_places(w);
    }
    return ok;
}

/* Begins with each piece in a row of its own. */
static bool open_joiner(joiner *w, const tit_matches *m) {
    tit_joined *j = w->to;
    const size_t places = (size_t)m->place_count + 1U;
    const size_t pieces = (size_t)m->piece_count + 1U;
    w->cut_capacity = (size_t)m->cut_count + m->cut_count / 4U + 1U;
    w->reach_capacity = w->cut_capacity;
    w->shift = tit_slot_shift(places * 2U);
    j->cuts = tit_new(w->cut_capacity * sizeof *j->cuts);
    j->places = tit_new(places * sizeof *j->places);
    j->heads = tit_new(pieces * sizeof *j->heads);
    j->offsets = tit_new(pieces * sizeof *j->offsets);
    j->sizes = tit_new(pieces * sizeof *j->sizes);
    w->reaches = tit_new(w->reach_capacity * sizeof *w->reaches);
    w->links = tit_new(pieces * sizeof *w->links);
    w->behind = tit_new(places * sizeof *w->behind);
    w->pair_of = tit_new(places * sizeof *w->pair_of);
    w->pairs = tit_new(places * sizeof *w->pairs);
    w->slots = tit_new(((size_t)1 << (64U - w->shift)) * sizeof *w->slots);
    if (j->cuts == NULL || j->places == NULL || j->heads == NULL || j->offsets == NULL || j->sizes == NULL ||
        w->reaches == NULL || w->links == NULL || w->behind == NULL || w->pair_of == NULL || w->pairs == NULL ||
        w->slots == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < m->piece_count; ++i) {
        const tit_piece *p = &m->pieces[i];
        w->links[i] = (link){.head = i, .next = NONE, .box_bottom = (int32_t)p->height, .box_width = (int32_t)p->width};
    }
    for (uint32_t i = 0; i < m->cut_count; ++i) {
        const tit_cut *cut = &m->cuts[i];
        j->cuts[i] = *cut;
        w->reaches[i] = (reach){
            .first = cut->piece,
            .last = cut->piece,
            .begins = cut->x == 0U,
            .ends = cut->x + cut->width == m->pieces[cut->piece].width,
        };
    }
    for (uint32_t i = 0; i < m->place_count; ++i) {
        j->places[i] = m->places[i];
    }
    return true;
}

static void close_joiner(joiner *w) {
    tit_drop(w->reaches);
    tit_drop(w->links);
    tit_drop(w->behind);
    tit_drop(w->pair_of);
    tit_drop(w->pairs);
    tit_drop(w->slots);
}

/* Closes the gaps between the places, and tells where each piece is in the box of its row. */
static void finish(joiner *w) {
    tit_joined *j = w->to;
    uint32_t count = 0;
    for (uint32_t i = 0; i < j->place_count; ++i) {
        if (j->places[i].cut != NONE) {
            j->places[count++] = j->places[i];
        }
    }
    j->place_count = count;
    for (uint32_t i = 0; i < j->matches->piece_count; ++i) {
        const link *l = &w->links[i];
        j->heads[i] = l->head;
        j->offsets[i] = (tit_spot){.x = (uint32_t)l->x, .y = (uint32_t)(l->y - w->links[l->head].box_top)};
        j->sizes[i] = (tit_spot){.x = (uint32_t)l->box_width, .y = (uint32_t)(l->box_bottom - l->box_top)};
    }
}

bool tit_join_letters(tit_joined *joined, const tit_matches *matches) {
    *joined = (tit_joined){
        .matches = matches,
        .cut_count = matches->cut_count,
        .place_count = matches->place_count,
    };
    joiner w = {.to = joined, .pieces = matches->pieces};
    bool ok = open_joiner(&w, matches) && find_behind(&w);
    bool goes_on = matches->place_count <= MOST_PLACES;
    for (uint32_t round = 0; ok && goes_on && round < ROUNDS; ++round) {
        ok = join_pairs(&w, &goes_on);
    }
    if (ok) {
        finish(&w);
    }
    close_joiner(&w);
    return ok;
}

void tit_free_joined(tit_joined *joined) {
    tit_drop(joined->cuts);
    tit_drop(joined->places);
    tit_drop(joined->heads);
    tit_drop(joined->offsets);
    tit_drop(joined->sizes);
    *joined = (tit_joined){0};
}
