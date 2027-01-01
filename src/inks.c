#include "inks.h"

#include <stdatomic.h>
#include <string.h>

#include "deep.h"
#include "logarithm.h"
#include "memory.h"

enum {
    MIN_INK = 600, /* pixels of a class that is worth its own part of the palette */
    ROUNDS = 1,
    SEED_SHARE = 5, /* one in this many pixels of a piece has a colour of the class that it joins at first */
};

typedef struct classifier {
    tit_inks *inks;
    const tit_pieces *pieces;
    tit_piece *list;
    tit_sheet_kind kind;
    uint32_t most; /* classes */
    uint32_t totals[TIT_CLASS_ROOM];
    float *costs; /* for each colour, about the bits that a pixel of it takes in each class */
} classifier;

/* The spans of one piece, or none when it is of another kind now. */
typedef struct piece_spans {
    const tit_span *first;
    const tit_span *end;
} piece_spans;

static piece_spans next_piece(const classifier *k, const tit_span *at) {
    const tit_span *all = k->pieces->spans + k->pieces->span_count;
    while (at < all && k->list[at->piece].sheet != k->kind) {
        at += 1;
    }
    const tit_span *end = at;
    while (end < all && end->piece == at->piece) {
        end += 1;
    }
    return (piece_spans){at, end};
}

static void add_piece(classifier *k, piece_spans spans, uint32_t pixel_class) {
    uint32_t *uses = k->inks->uses + pixel_class;
    k->list[spans.first->piece].pixel_class = pixel_class;
    for (const tit_span *s = spans.first; s < spans.end; ++s) {
        const tit_tally *tallies = k->pieces->tallies + s->tallies;
        for (uint32_t i = 0; i < s->tally_count; ++i) {
            uses[(size_t)tallies[i].number * TIT_CLASS_ROOM] += tallies[i].uses;
            k->totals[pixel_class] += tallies[i].uses;
        }
    }
}

/* The first classes: a piece joins the one that has most of its colours, or begins one. */
static void seed(classifier *k) {
    tit_inks *inks = k->inks;
    for (piece_spans p = next_piece(k, k->pieces->spans); p.first < p.end; p = next_piece(k, p.end)) {
        uint32_t ink = 0;
        uint32_t shared[TIT_CLASS_ROOM] = {0};
        for (const tit_span *s = p.first; s < p.end; ++s) {
            const tit_tally *tallies = k->pieces->tallies + s->tallies;
            for (uint32_t t = 0; t < s->tally_count; ++t) {
                const uint32_t uses = tallies[t].uses;
                const uint32_t *all = inks->uses + (size_t)tallies[t].number * TIT_CLASS_ROOM;
                ink += uses;
                for (uint32_t c = 0; c < TIT_CLASS_ROOM; ++c) {
                    shared[c] += (all[c] != 0U) ? uses : 0U;
                }
            }
        }
        uint32_t best = 0;
        for (uint32_t c = 1; c < inks->classes; ++c) {
            best = (shared[c] > shared[best]) ? c : best;
        }
        if (inks->classes == 0U || (shared[best] * SEED_SHARE < ink && inks->classes < k->most)) {
            best = inks->classes++;
        }
        add_piece(k, p, best);
    }
}

static void price_colours(classifier *k) {
    const tit_inks *inks = k->inks;
    const uint32_t colours = k->pieces->colours.count;
    float log_totals[TIT_CLASS_ROOM];
    for (uint32_t c = 0; c < TIT_CLASS_ROOM; ++c) {
        log_totals[c] = tit_log2(k->totals[c] + colours + 1U) + 3.0F;
    }
    for (uint32_t i = 0; i < colours; ++i) {
        const uint32_t *uses = inks->uses + (size_t)i * TIT_CLASS_ROOM;
        float *costs = k->costs + (size_t)i * TIT_CLASS_ROOM;
        for (uint32_t c = 0; c < TIT_CLASS_ROOM; ++c) {
            costs[c] = log_totals[c] - ((uses[c] > 0U) ? tit_log2(uses[c] * 8U + 1U) : 0.0F);
        }
    }
}

/* Moves each piece to the class whose colours suit it best, among those that are allowed. */
static void reassign(classifier *k, uint32_t allowed) {
    tit_inks *inks = k->inks;
    const uint32_t colours = k->pieces->colours.count;
    price_colours(k);
    memset(inks->uses, 0, (size_t)TIT_CLASS_ROOM * colours * sizeof *inks->uses);
    memset(k->totals, 0, sizeof k->totals);
    for (piece_spans p = next_piece(k, k->pieces->spans); p.first < p.end; p = next_piece(k, p.end)) {
        float cost[TIT_CLASS_ROOM] = {0};
        for (const tit_span *s = p.first; s < p.end; ++s) {
            const tit_tally *tallies = k->pieces->tallies + s->tallies;
            for (uint32_t t = 0; t < s->tally_count; ++t) {
                const float uses = (float)tallies[t].uses;
                const float *costs = k->costs + (size_t)tallies[t].number * TIT_CLASS_ROOM;
                for (uint32_t c = 0; c < TIT_CLASS_ROOM; ++c) {
                    cost[c] += costs[c] * uses;
                }
            }
        }
        uint32_t best = (uint32_t)__builtin_ctz(allowed);
        for (uint32_t c = best + 1U; c < inks->classes; ++c) {
            best = ((allowed >> c & 1U) != 0U && cost[c] < cost[best]) ? c : best;
        }
        add_piece(k, p, best);
    }
}

/* Closes the gaps that classes without pieces have left. */
static void renumber(classifier *k, uint32_t pieces) {
    tit_inks *inks = k->inks;
    uint32_t numbers[TIT_CLASS_ROOM] = {0};
    uint32_t count = 0;
    for (uint32_t c = 0; c < inks->classes; ++c) {
        if (k->totals[c] > 0U) {
            numbers[c] = count++;
        }
    }
    for (uint32_t i = 0; count < inks->classes && i < k->pieces->colours.count; ++i) {
        uint32_t *uses = inks->uses + (size_t)i * TIT_CLASS_ROOM;
        for (uint32_t c = 0; c < inks->classes; ++c) {
            if (k->totals[c] > 0U) {
                uses[numbers[c]] = uses[c];
            }
        }
    }
    for (uint32_t i = 0; i < pieces; ++i) {
        tit_piece *p = &k->list[i];
        if (p->sheet == k->kind) { /* other threads may read the others */
            p->pixel_class = numbers[p->pixel_class];
        }
    }
    inks->classes = (count > 0U) ? count : 1U;
}

bool tit_class_inks(tit_inks *inks, const tit_pieces *pieces, tit_matches *matches, tit_sheet_kind kind,
                    uint32_t most) {
    const size_t size = (size_t)TIT_CLASS_ROOM * pieces->colours.count;
    *inks = (tit_inks){.uses = tit_new_zeroed(size, sizeof *inks->uses)};
    classifier k = {.inks = inks, .pieces = pieces, .list = matches->pieces, .kind = kind, .most = most};
    k.costs = tit_new(size * sizeof *k.costs);
    const bool ok = inks->uses != NULL && k.costs != NULL;
    if (ok) {
        seed(&k);
        for (uint32_t round = 0; round < ROUNDS && inks->classes > 1U; ++round) {
            uint32_t allowed = 0;
            uint32_t largest = 0;
            for (uint32_t c = 0; c < inks->classes; ++c) {
                allowed |= (k.totals[c] >= MIN_INK) ? 1U << c : 0U;
                largest = (k.totals[c] > k.totals[largest]) ? c : largest;
            }
            reassign(&k, allowed | 1U << largest);
        }
        renumber(&k, matches->piece_count);
    }
    tit_drop(k.costs);
    return ok;
}

/* The part of a palette that belongs to one class. */
typedef struct part {
    uint32_t *numbers; /* of the colours in it, and its memory */
    uint32_t *values;
    uint32_t *uses;
    uint32_t *rank;
    uint32_t count;
} part;

typedef struct layout {
    const tit_inks *inks;
    const tit_colours *colours;
    bool is_swapped; /* blue comes first */
    const tit_deep *deep; /* what cells stand for, or null */
    part parts[TIT_MAX_CLASSES];
    _Atomic bool failed;
} layout;

/* A colour that several classes use stands in each that uses it more than once, or else in the first one. */
static void choose_colours(void *context, uint32_t worker, uint32_t index) {
    layout *l = context;
    (void)worker;
    part *p = &l->parts[index];
    const uint32_t colours = l->colours->count;
    p->numbers = tit_new(4U * (size_t)colours * sizeof *p->numbers);
    if (p->numbers == NULL) {
        atomic_store(&l->failed, true);
        return;
    }
    p->values = p->numbers + colours;
    p->uses = p->values + colours;
    p->rank = p->uses + colours;
    p->numbers[0] = 0;
    p->values[0] = 0;
    p->uses[0] = UINT32_MAX;
    p->count = 1;
    for (uint32_t i = 1; i < colours; ++i) {
        const uint32_t *all = l->inks->uses + (size_t)i * TIT_CLASS_ROOM;
        const uint32_t own = all[index];
        if (own == 0U) {
            continue;
        }
        bool belongs = true;
        for (uint32_t c = 0; own == 1U && c < l->inks->classes; ++c) {
            const uint32_t other = all[c];
            belongs = belongs && (c == index || other == 0U || (other == 1U && c > index));
        }
        if (belongs) {
            p->numbers[p->count] = i;
            p->values[p->count] = l->colours->values[i];
            p->uses[p->count++] = own;
        }
    }
    if (!tit_rank_colours(p->values, p->uses, p->count, 9U, l->is_swapped, p->rank)) {
        atomic_store(&l->failed, true);
    }
}

/* Puts the parts one behind the other. */
static bool join_parts(tit_ink_palette *palette, const layout *l, const tit_frame *frame) {
    const uint32_t kept = frame->is_grey ? 1U : 3U; /* a further one, alpha, is 0 throughout */
    const uint32_t colours = l->colours->count;
    const uint32_t classes = l->inks->classes;
    const size_t all = (size_t)colours * classes;
    for (uint32_t c = 0; c < classes; ++c) {
        palette->starts[c] = palette->count;
        palette->count += l->parts[c].count;
    }
    palette->places = tit_new(all * sizeof *palette->places);
    palette->values = tit_new_zeroed((size_t)palette->count * tit_frame_channels(frame), sizeof *palette->values);
    if (palette->places == NULL || palette->values == NULL) {
        return false;
    }
    memset(palette->places, 255, all * sizeof *palette->places);
    for (uint32_t c = 0; c < classes; ++c) {
        const part *p = &l->parts[c];
        for (uint32_t i = 0; i < p->count; ++i) {
            const uint32_t place = palette->starts[c] + p->rank[i];
            const uint32_t cell = l->is_swapped ? tit_swap_cell(p->values[i]) : p->values[i];
            int32_t samples[TIT_DEEP_CHANNELS] = {tit_cell_channel(cell, 0U), tit_cell_channel(cell, 1U),
                                                  tit_cell_channel(cell, 2U)};
            if (l->deep != NULL) {
                tit_deep_cell_samples(l->deep, cell, samples);
            }
            for (uint32_t channel = 0; channel < kept; ++channel) {
                palette->values[(size_t)channel * palette->count + place] = samples[channel];
            }
            palette->places[(size_t)c * colours + p->numbers[i]] = place;
        }
    }
    for (size_t i = 0; i < all; ++i) { /* a colour that is used once here can stand with another class */
        const uint32_t uses = l->inks->uses[i % colours * TIT_CLASS_ROOM + i / colours];
        for (uint32_t k = 0; uses == 1U && palette->places[i] == UINT32_MAX && k < classes; ++k) {
            palette->places[i] = palette->places[(size_t)k * colours + i % colours];
        }
    }
    return true;
}

bool tit_lay_out_inks(tit_ink_palette *palette, tit_pool *pool, const tit_inks *inks, const tit_pieces *pieces,
                      const tit_frame *frame) {
    const tit_view *view = pieces->words->view;
    layout l = {.inks = inks, .colours = &pieces->colours, .is_swapped = view->is_swapped, .deep = view->deep};
    tit_pool_run(pool, inks->classes, choose_colours, &l);
    const bool ok = !atomic_load(&l.failed) && join_parts(palette, &l, frame);
    for (uint32_t c = 0; c < TIT_MAX_CLASSES; ++c) {
        tit_drop(l.parts[c].numbers);
    }
    return ok;
}

void tit_free_inks(tit_inks *inks) {
    tit_drop(inks->uses);
    *inks = (tit_inks){0};
}

void tit_free_ink_palette(tit_ink_palette *palette) {
    tit_drop(palette->values);
    tit_drop(palette->places);
}
