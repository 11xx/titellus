#include "patches.h"

#include <math.h>

#include "memory.h"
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

/* The first way has room for all numbers. The second tells more apart, which pays in long lists of places. */
enum { WAYS = 2 };
static const tit_uint_config ways[WAYS] = {{.split = 4, .msb = 2, .lsb = 0}, {.split = 7, .msb = 1, .lsb = 1}};

/* A list of patches as it is written in one of these ways. */
typedef struct patch_list {
    tit_symbols symbols;
    tit_uint_config config;
    uint32_t extra_bits;
    bool fits;
} patch_list;

static void push(patch_list *s, uint32_t context, uint32_t value) {
    const tit_token t = tit_tokenize(s->config, value);
    s->fits = s->fits && t.token < TIT_TOKENS;
    if (s->fits) {
        tit_push_token(&s->symbols, context, t);
        s->extra_bits += t.extra_bits;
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

/* Lists the patches in one of the ways, and says how many bits that takes: infinitely many if it does not fit. */
static float list_patches(patch_list *s, uint32_t way, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                          tit_patch_alpha alpha) {
    s->config = ways[way];
    s->fits = true;
    push(s, PATCH_COUNT, count);
    for (uint32_t i = 0; i < count; ++i) {
        push_patch(s, &patches[i], spots, alpha);
    }
    float bits = (float)s->extra_bits;
    for (uint32_t c = 0; c < CONTEXTS; ++c) {
        bits += tit_counts_cost(s->symbols.counts->of[c], TIT_TOKENS);
    }
    return s->fits ? bits : INFINITY;
}

static bool put_list(tit_bits *out, tit_pool *pool, const patch_list *s) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_codes codes = {0};
    bool ok = scratch != NULL && tit_group_contexts(&codes, s->symbols.counts, CONTEXTS, false);
    if (ok) {
        const tit_stream_kind kind = {.map = codes.map, .contexts = CONTEXTS, .config = s->config};
        ok = tit_put_codes(out, pool, &codes, s->symbols.counts, CONTEXTS, &kind, scratch) &&
             tit_put_symbols(out, &codes, &s->symbols);
    }
    tit_free_codes(&codes);
    tit_drop(scratch);
    return ok;
}

bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     tit_patch_alpha alpha) {
    patch_list lists[WAYS] = {{.fits = false}};
    tit_counts *counts = tit_new_zeroed(WAYS, sizeof *counts);
    size_t room = 1U + count * 6U;
    for (uint32_t i = 0; i < count; ++i) {
        room += patches[i].count * 4U;
    }
    uint32_t best = 0;
    float least = INFINITY;
    bool ok = counts != NULL;
    for (uint32_t w = 0; w < WAYS && ok; ++w) {
        lists[w].symbols.counts = &counts[w];
        ok = tit_symbols_reserve(&lists[w].symbols, room);
        const float bits = ok ? list_patches(&lists[w], w, patches, count, spots, alpha) : INFINITY;
        best = (bits < least) ? w : best;
        least = (bits < least) ? bits : least;
    }
    ok = ok && put_list(out, pool, &lists[best]);
    for (uint32_t w = 0; w < WAYS; ++w) {
        tit_drop(lists[w].symbols.items);
    }
    tit_drop(counts);
    return ok;
}
