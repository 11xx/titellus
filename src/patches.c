#include "patches.h"

#include <string.h>

#include "logarithm.h"
#include "memory.h"
#include "numbers.h"
#include "symbols.h"

/* The contexts are the format's own. */
enum {
    PATCH_COUNT,
    SLOT,
    SIZE,
    PLACE_IN_SHEET,
    FIRST_SPOT,
    MODE,
    NEXT_SPOT,
    SPOT_COUNT,
    CONTEXTS = 10,
    MODE_KEEP = 0,
    MODE_REPLACE = 1,
    MODE_ADD = 2,
};

/*
 * Fine tokens tell more numbers apart. Plain ones fit all numbers and take less to describe on short lists. Long
 * lists can copy runs of numbers, with tokens from TIT_FIRST_LENGTH up reserved for lengths.
 */
enum {
    FINE,
    PLAIN,
    COPIED,
    WAYS,
    SHORT_LIST = 1 << 10, /* numbers */
    MANY_SPOTS = 10000, /* enough for copies of whole runs to pay */
    COPY_WINDOW = 1 << 20, /* numbers, so every distance fits */
};
static const tit_uint_config fine = {.split = 7, .msb = 1, .lsb = 1};
static const tit_uint_config plain = {.split = 4, .msb = 2, .lsb = 0};

/* A list of patches as it is written in one of these ways. */
typedef struct patch_list {
    tit_symbols symbols;
    tit_uint_config config;
    uint32_t *values; /* the numbers before they became tokens, for a trial with copies */
    bool fits;
} patch_list;

static void push(patch_list *s, uint32_t context, uint32_t value) {
    const tit_token t = tit_tokenize(s->config, value);
    if (s->values != NULL) {
        s->values[s->symbols.count] = value;
    }
    s->fits = s->fits && t.token < (s->values != NULL ? TIT_FIRST_LENGTH : TIT_TOKENS);
    if (s->fits) {
        tit_push_token(&s->symbols, context, t);
    }
}

static void push_patch(patch_list *s, const tit_patch *p, const tit_spot *spots, tit_patch_alpha alpha) {
    push(s, SLOT, p->slot);
    push(s, PLACE_IN_SHEET, p->x);
    push(s, PLACE_IN_SHEET, p->y);
    push(s, SIZE, p->width - 1U);
    push(s, SIZE, p->height - 1U);
    push(s, SPOT_COUNT, p->count - 1U);
    for (uint32_t i = 0; i < p->count; ++i) {
        const tit_spot *spot = &spots[p->first + i];
        if (i == 0U) {
            push(s, FIRST_SPOT, spot->x);
            push(s, FIRST_SPOT, spot->y);
        } else {
            push(s, NEXT_SPOT, tit_pack_signed((int32_t)spot->x - (int32_t)spot[-1].x));
            push(s, NEXT_SPOT, tit_pack_signed((int32_t)spot->y - (int32_t)spot[-1].y));
        }
        push(s, MODE, p->replaces ? MODE_REPLACE : MODE_ADD);
        if (alpha != TIT_PATCH_NO_ALPHA) {
            push(s, MODE, (alpha == TIT_PATCH_ADD_ALPHA) ? MODE_ADD : MODE_KEEP);
        }
    }
}

/* Lists the patches in one of the ways, as far as they fit. */
static void list_patches(patch_list *s, uint32_t way, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                         tit_patch_alpha alpha) {
    s->config = (way == FINE) ? fine : plain;
    s->fits = true;
    push(s, PATCH_COUNT, count);
    for (uint32_t i = 0; s->fits && i < count; ++i) {
        push_patch(s, &patches[i], spots, alpha);
    }
}

/* Prices each number by its own context. A run can straddle fields, including their changes of context. */
static bool copy_runs(patch_list *list) {
    tit_symbols *s = &list->symbols;
    const uint32_t count = (uint32_t)s->count;
    uint32_t *spent = list->values + count;
    for (uint32_t c = 0; c < CONTEXTS; ++c) {
        uint32_t *cost = s->counts->of[c];
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            total += cost[t];
        }
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            if (cost[t] != 0U) {
                cost[t] = (uint32_t)((tit_log2(total) - tit_log2(cost[t])) * TIT_COST_BIT);
            }
        }
    }
    spent[0] = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const tit_symbol a = s->items[i];
        const uint32_t price = s->counts->of[tit_symbol_context(a)][tit_symbol_token(a)];
        spent[i + 1U] = spent[i] + price + tit_symbol_bits(a) * TIT_COST_BIT;
    }
    tit_copies copies = {0};
    const bool ok = tit_find_copies(&copies, list->values, spent, count, false);
    if (ok) {
        memset(s->counts->of, 0, (CONTEXTS + 1U) * sizeof *s->counts->of);
        s->count = 0;
        tit_keep_symbols(s, count, &copies, CONTEXTS, 0U, NULL);
    }
    tit_drop(copies.items);
    return ok;
}

static bool put_list(tit_bits *out, tit_pool *pool, const patch_list *s) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_codes codes = {0};
    const bool copies = s->values != NULL;
    const uint32_t contexts = copies ? CONTEXTS + 1U : CONTEXTS;
    bool ok = scratch != NULL && tit_group_contexts(&codes, s->symbols.counts, contexts, copies);
    if (ok) {
        const tit_stream_kind kind = {
            .map = codes.map, .contexts = contexts, .has_copies = copies, .config = s->config};
        ok = tit_put_codes(out, pool, &codes, s->symbols.counts, contexts, &kind, scratch) &&
             tit_put_symbols(out, &codes, &s->symbols);
    }
    tit_free_codes(&codes);
    tit_drop(scratch);
    return ok;
}

static uint64_t length_of(const tit_bits *bits) {
    return (uint64_t)bits->len * 8U + bits->count;
}

bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     tit_patch_alpha alpha) {
    patch_list list = {.fits = false};
    tit_bits written[WAYS] = {{0}};
    size_t places = 0;
    for (uint32_t i = 0; i < count; ++i) {
        places += patches[i].count;
    }
    const size_t room = 1U + (size_t)count * 6U + places * 4U;
    bool ok = tit_symbols_reserve(&list.symbols, room);
    uint32_t best = WAYS;
    for (uint32_t w = 0; ok && w < WAYS; ++w) {
        if (w == PLAIN && best != WAYS && room > SHORT_LIST) {
            continue;
        }
        if (w == COPIED) {
            if (places < MANY_SPOTS || room > COPY_WINDOW) {
                break;
            }
            list.values = tit_new((2U * room + 1U) * sizeof *list.values);
            ok = list.values != NULL;
        }
        tit_drop(list.symbols.counts);
        list.symbols.count = 0;
        list.symbols.counts = tit_new_zeroed(1, sizeof *list.symbols.counts);
        ok = ok && list.symbols.counts != NULL;
        if (ok) {
            list_patches(&list, w, patches, count, spots, alpha);
        }
        if (ok && list.fits) {
            ok = (w != COPIED || copy_runs(&list)) && put_list(&written[w], pool, &list);
            best = (best == WAYS || length_of(&written[w]) < length_of(&written[best])) ? w : best;
        }
    }
    ok = ok && best < WAYS && tit_put_bits(out, &written[best]);
    tit_drop(list.values);
    for (uint32_t w = 0; w < WAYS; ++w) {
        tit_drop(written[w].data);
    }
    tit_drop(list.symbols.items);
    tit_drop(list.symbols.counts);
    return ok;
}
