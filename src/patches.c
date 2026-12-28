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
    MODE_ADD = 2,
};

static const tit_uint_config number_config = {.split = 4, .msb = 2, .lsb = 0};

static void push(tit_symbols *s, uint32_t context, uint32_t value) {
    tit_push(s, context, number_config, value);
}

static void push_patch(tit_symbols *s, const tit_patch *p, const tit_spot *spots, bool has_alpha) {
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
        push(s, MODE, MODE_ADD);
        if (has_alpha) {
            push(s, MODE, MODE_KEEP);
        }
    }
}

bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     bool has_alpha) {
    tit_counts *counts = tit_new_zeroed(1, sizeof *counts);
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_symbols symbols = {.counts = counts};
    tit_codes codes = {0};
    size_t spot_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        spot_count += patches[i].count;
    }
    bool ok = counts != NULL && scratch != NULL && tit_symbols_reserve(&symbols, 1U + count * 6U + spot_count * 4U);
    if (ok) {
        push(&symbols, PATCH_COUNT, count);
        for (uint32_t i = 0; i < count; ++i) {
            push_patch(&symbols, &patches[i], spots, has_alpha);
        }
        ok = tit_group_contexts(&codes, counts, CONTEXTS, false);
    }
    if (ok) {
        const tit_stream_kind kind = {.map = codes.map, .contexts = CONTEXTS, .config = number_config};
        ok = tit_put_codes(out, pool, &codes, counts, CONTEXTS, &kind, scratch) &&
             tit_put_symbols(out, &codes, &symbols);
    }
    tit_drop(symbols.items);
    tit_drop(counts);
    tit_drop(scratch);
    tit_free_codes(&codes);
    return ok;
}
