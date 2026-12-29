#include "patches.h"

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

/*
 * The first way tells more numbers apart, which pays in all but short lists. The second has room for all numbers. A
 * short list, of which a recording has thousands, is written in both, and the smaller one is taken.
 */
enum {
    WAYS = 2,
    SHORT_LIST = 1 << 10, /* numbers */
};
static const tit_uint_config ways[WAYS] = {{.split = 7, .msb = 1, .lsb = 1}, {.split = 4, .msb = 2, .lsb = 0}};

/* A list of patches as it is written in one of these ways. */
typedef struct patch_list {
    tit_symbols symbols;
    tit_uint_config config;
    bool fits;
} patch_list;

static void push(patch_list *s, uint32_t context, uint32_t value) {
    const tit_token t = tit_tokenize(s->config, value);
    s->fits = s->fits && t.token < TIT_TOKENS;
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
    s->config = ways[way];
    s->fits = true;
    push(s, PATCH_COUNT, count);
    for (uint32_t i = 0; s->fits && i < count; ++i) {
        push_patch(s, &patches[i], spots, alpha);
    }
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

static uint64_t length_of(const tit_bits *bits) {
    return (uint64_t)bits->len * 8U + bits->count;
}

bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     tit_patch_alpha alpha) {
    patch_list list = {.fits = false};
    tit_bits written[WAYS] = {{0}};
    size_t room = 1U + count * 6U;
    for (uint32_t i = 0; i < count; ++i) {
        room += patches[i].count * 4U;
    }
    bool ok = tit_symbols_reserve(&list.symbols, room);
    uint32_t best = WAYS;
    for (uint32_t w = 0; ok && w < WAYS && (best == WAYS || room <= SHORT_LIST); ++w) {
        tit_drop(list.symbols.counts);
        list.symbols.count = 0;
        list.symbols.counts = tit_new_zeroed(1, sizeof *list.symbols.counts);
        ok = list.symbols.counts != NULL;
        if (ok) {
            list_patches(&list, w, patches, count, spots, alpha);
        }
        if (ok && list.fits) {
            ok = put_list(&written[w], pool, &list);
            best = (best == WAYS || length_of(&written[w]) < length_of(&written[best])) ? w : best;
        }
    }
    ok = ok && best < WAYS && tit_put_bits(out, &written[best]);
    for (uint32_t w = 0; w < WAYS; ++w) {
        tit_drop(written[w].data);
    }
    tit_drop(list.symbols.items);
    tit_drop(list.symbols.counts);
    return ok;
}
