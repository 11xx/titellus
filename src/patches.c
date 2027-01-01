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
 * Letters often keep to a grid, so that a few distances come again and again. With prefix codes each number up to some
 * power of two can be a token of its own, and every context has the power that suits it. A short list, of which a
 * recording has thousands, is also written with the other codes, which take less to describe, and a long one with those
 * and copies of whole runs. The shortest is kept.
 */
enum {
    LEAST_SPLIT = 4,
    MOST_SPLIT = 12,
    SPLIT_STEP = 2, /* of those that are tried */
    MSB = 1,
    LSB = 1,
    TOKENS = (1 << MOST_SPLIT) + ((32 - MOST_SPLIT) << (MSB + LSB)),
    SHORT_LIST = 1 << 10, /* numbers */
    MANY_SPOTS = 10000, /* enough for copies of whole runs to pay */
    COPY_WINDOW = 1 << 20, /* numbers, so every distance fits */
    TOKEN_BITS = 3, /* that a token takes in the description of its code, about, */
    NEAR_BITS = 5, /* and more where tokens before it are not used, few or many */
    FAR_BITS = 9,
    NEAR_TOKENS = 10,
};
static const tit_uint_config other_config = {.split = 4, .msb = 2, .lsb = 0};

/* What a list says, number by number. */
typedef struct patch_numbers {
    uint32_t *values;
    uint8_t *contexts;
    size_t count;
} patch_numbers;

static void add_number(patch_numbers *n, uint32_t context, uint32_t value) {
    n->values[n->count] = value;
    n->contexts[n->count++] = (uint8_t)context;
}

static void add_patch(patch_numbers *n, const tit_patch *p, const tit_spot *spots, tit_patch_alpha alpha) {
    add_number(n, SLOT, p->slot);
    add_number(n, PLACE_IN_SHEET, p->x);
    add_number(n, PLACE_IN_SHEET, p->y);
    add_number(n, SIZE, p->width - 1U);
    add_number(n, SIZE, p->height - 1U);
    add_number(n, SPOT_COUNT, p->count - 1U);
    for (uint32_t i = 0; i < p->count; ++i) {
        const tit_spot *spot = &spots[p->first + i];
        if (i == 0U) {
            add_number(n, FIRST_SPOT, spot->x);
            add_number(n, FIRST_SPOT, spot->y);
        } else {
            add_number(n, NEXT_SPOT, tit_pack_signed((int32_t)spot->x - (int32_t)spot[-1].x));
            add_number(n, NEXT_SPOT, tit_pack_signed((int32_t)spot->y - (int32_t)spot[-1].y));
        }
        add_number(n, MODE, p->replaces ? MODE_REPLACE : MODE_ADD);
        if (alpha != TIT_PATCH_NO_ALPHA) {
            add_number(n, MODE, (alpha == TIT_PATCH_ADD_ALPHA) ? MODE_ADD : MODE_KEEP);
        }
    }
}

static bool list_numbers(patch_numbers *n, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                         tit_patch_alpha alpha) {
    size_t room = 1U + (size_t)count * 6U;
    for (uint32_t i = 0; i < count; ++i) {
        room += (size_t)patches[i].count * 4U;
    }
    n->values = tit_new(room * sizeof *n->values);
    n->contexts = tit_new(room);
    if (n->values == NULL || n->contexts == NULL) {
        return false;
    }
    add_number(n, PATCH_COUNT, count);
    for (uint32_t i = 0; i < count; ++i) {
        add_patch(n, &patches[i], spots, alpha);
    }
    return true;
}

/* Numbers that share their token even when there are the most of them, by the least one. */
typedef struct used_number {
    uint32_t value;
    uint32_t count;
} used_number;

/* A prefix code for each context. */
typedef struct prefix_list {
    uint32_t counts[CONTEXTS][TOKENS]; /* at first with the most tokens, then as they are written */
    tit_prefix_code codes[CONTEXTS][TOKENS];
    tit_uint_config configs[CONTEXTS];
    uint32_t sizes[CONTEXTS]; /* tokens up to the last one that is used */
    uint32_t spare[TOKENS]; /* all 0 between uses */
    used_number used[TOKENS]; /* of the context at hand, without gaps */
    uint32_t used_count;
} prefix_list;

static tit_uint_config config_of(uint32_t split) {
    return (tit_uint_config){.split = (uint8_t)split, .msb = MSB, .lsb = LSB};
}

/* The least number that has this token with the most tokens. All that have it share theirs with fewer tokens too. */
static uint32_t least_with(uint32_t token) {
    if (token >> MOST_SPLIT == 0U) {
        return token;
    }
    const uint32_t kind = token - (1U << MOST_SPLIT);
    const uint32_t bits = MOST_SPLIT + (kind >> (MSB + LSB));
    return 1U << bits | (kind >> LSB & 1U) << (bits - MSB) | (kind & 1U);
}

/* Counts the tokens of the context at hand in the spare counts, and returns the raw bits behind them. */
static uint64_t count_tokens(prefix_list *p, tit_uint_config config) {
    uint64_t raw = 0;
    for (uint32_t i = 0; i < p->used_count; ++i) {
        const tit_token token = tit_tokenize(config, p->used[i].value);
        p->spare[token.token] += p->used[i].count;
        raw += (uint64_t)p->used[i].count * token.extra_bits;
    }
    return raw;
}

/* About the bits that a code and the numbers written with it take. Clears the counts. */
static float price_counts(uint32_t *counts, uint32_t size) {
    uint32_t total = 0;
    uint32_t used = 0;
    uint32_t next = 0;
    float bits = 0.0F;
    for (uint32_t t = 0; t < size; ++t) {
        const uint32_t count = counts[t];
        if (count != 0U) {
            const uint32_t gap = (t - next > NEAR_TOKENS) ? FAR_BITS : (t > next) ? NEAR_BITS : 0U;
            bits += (float)(TOKEN_BITS + gap) - (float)count * tit_log2(count);
            total += count;
            used += 1U;
            next = t + 1U;
            counts[t] = 0;
        }
    }
    return (used <= 1U) ? 0.0F : bits + (float)total * tit_log2(total);
}

/* Finds how the numbers of a context are written best, and counts their tokens in that way. */
static void choose_config(prefix_list *p, uint32_t context) {
    float least = 0.0F;
    uint32_t best = MOST_SPLIT;
    uint32_t *counts = p->counts[context];
    const uint32_t size = tit_alphabet_size(counts, TOKENS); /* with fewer tokens none is higher */
    p->used_count = 0;
    for (uint32_t t = 0; t < size; ++t) {
        if (counts[t] != 0U) {
            p->used[p->used_count++] = (used_number){.value = least_with(t), .count = counts[t]};
        }
    }
    for (uint32_t split = LEAST_SPLIT; split <= MOST_SPLIT; split += SPLIT_STEP) {
        const uint32_t most = (1U << split) + ((32U - split) << (MSB + LSB));
        const float raw = (float)count_tokens(p, config_of(split));
        const float bits = raw + price_counts(p->spare, (most < size) ? most : size);
        if (split == LEAST_SPLIT || bits < least) {
            least = bits;
            best = split;
        }
    }
    p->configs[context] = config_of(best);
    (void)count_tokens(p, p->configs[context]);
    memcpy(counts, p->spare, size * sizeof *counts);
    memset(p->spare, 0, size * sizeof *p->spare);
    p->sizes[context] = tit_alphabet_size(counts, size);
}

static bool put_prefix_codes(tit_bits *out, prefix_list *p, tit_code_scratch *scratch) {
    uint8_t map[CONTEXTS];
    for (uint32_t c = 0; c < CONTEXTS; ++c) {
        map[c] = (uint8_t)c;
    }
    bool ok = tit_bits_reserve(out, 8U);
    if (ok) {
        tit_put(out, 0U, 1U); /* no copies */
        ok = tit_put_context_map(out, map, CONTEXTS, scratch) && tit_bits_reserve(out, 8U);
    }
    if (ok) {
        tit_put(out, 1U, 1U); /* prefix codes */
    }
    for (uint32_t c = 0; ok && c < CONTEXTS; ++c) {
        ok = tit_put_uint_config(out, p->configs[c], TIT_MAX_CODE_BITS);
    }
    for (uint32_t c = 0; ok && c < CONTEXTS; ++c) {
        ok = tit_put_alphabet_size(out, p->sizes[c]);
    }
    for (uint32_t c = 0; ok && c < CONTEXTS; ++c) {
        tit_build_code(p->counts[c], p->sizes[c], p->codes[c], scratch);
        ok = tit_put_code(out, p->counts[c], p->codes[c], p->sizes[c], scratch);
    }
    return ok;
}

static bool put_prefix_list(tit_bits *out, const patch_numbers *n) {
    enum { NUMBER_BYTES = 6 }; /* a code and raw bits, at most */
    prefix_list *p = tit_new_zeroed(1, sizeof *p);
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    bool ok = p != NULL && scratch != NULL;
    for (size_t i = 0; ok && i < n->count; ++i) {
        p->counts[n->contexts[i]][tit_tokenize(config_of(MOST_SPLIT), n->values[i]).token] += 1U;
    }
    for (uint32_t c = 0; ok && c < CONTEXTS; ++c) {
        choose_config(p, c);
    }
    ok = ok && put_prefix_codes(out, p, scratch) && tit_bits_reserve(out, n->count * NUMBER_BYTES);
    for (size_t i = 0; ok && i < n->count; ++i) {
        const uint32_t context = n->contexts[i];
        const tit_token t = tit_tokenize(p->configs[context], n->values[i]);
        const tit_prefix_code code = p->codes[context][t.token];
        tit_put(out, code.bits | (uint64_t)t.extra << code.len, code.len + t.extra_bits);
    }
    tit_drop(p);
    tit_drop(scratch);
    return ok;
}

/* Turns counts into what each token costs, in the unit of copies.h. */
static void price_tokens(tit_counts *counts) {
    for (uint32_t c = 0; c < CONTEXTS; ++c) {
        uint32_t *of = counts->of[c];
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            total += of[t];
        }
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            of[t] = (of[t] != 0U) ? (uint32_t)((tit_log2(total) - tit_log2(of[t])) * (float)TIT_COST_BIT) : 0U;
        }
    }
}

/* Puts copies in the place of runs that are there already, if it finds some. They may go across patches. */
static bool copy_runs(tit_symbols *s, const patch_numbers *n, bool *has_copies) {
    const uint32_t count = (uint32_t)n->count;
    uint32_t *spent = tit_new((n->count + 1U) * sizeof *spent);
    if (spent == NULL) {
        return false;
    }
    price_tokens(s->counts);
    spent[0] = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const tit_symbol a = s->items[i];
        const uint32_t price = s->counts->of[tit_symbol_context(a)][tit_symbol_token(a)];
        spent[i + 1U] = spent[i] + price + tit_symbol_bits(a) * TIT_COST_BIT;
    }
    tit_copies copies = {0};
    const bool ok = tit_find_copies(&copies, n->values, spent, count, false);
    if (ok) {
        memset(s->counts, 0, sizeof *s->counts);
        s->count = 0;
        tit_keep_symbols(s, count, &copies, CONTEXTS, 0U, NULL);
        *has_copies = copies.count > 0U;
    }
    tit_drop(copies.items);
    tit_drop(spent);
    return ok;
}

/* Whether copies may pay, and no number has a token that would mean the length of one. */
static bool may_copy(const patch_numbers *n, size_t spots) {
    bool may = spots >= MANY_SPOTS && n->count <= COPY_WINDOW;
    for (size_t i = 0; may && i < n->count; ++i) {
        may = tit_tokenize(other_config, n->values[i]).token < TIT_FIRST_LENGTH;
    }
    return may;
}

/* Writes the list with the other codes, and with copies if it may have some. */
static bool put_other_list(tit_bits *out, tit_pool *pool, const patch_numbers *n, bool has_copies) {
    tit_symbols symbols = {.counts = tit_new_zeroed(1, sizeof *symbols.counts)};
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_codes codes = {0};
    bool ok = symbols.counts != NULL && scratch != NULL && tit_symbols_reserve(&symbols, n->count);
    for (size_t i = 0; ok && i < n->count; ++i) {
        tit_push(&symbols, n->contexts[i], other_config, n->values[i]);
    }
    ok = ok && (!has_copies || copy_runs(&symbols, n, &has_copies));
    const uint32_t contexts = has_copies ? CONTEXTS + 1U : CONTEXTS; /* the last one is for distances */
    ok = ok && tit_group_contexts(&codes, symbols.counts, contexts, has_copies);
    if (ok) {
        const tit_stream_kind kind = {
            .map = codes.map, .contexts = contexts, .has_copies = has_copies, .config = other_config};
        ok = tit_put_codes(out, pool, &codes, symbols.counts, contexts, &kind, scratch) &&
             tit_put_symbols(out, &codes, &symbols);
    }
    tit_free_codes(&codes);
    tit_drop(symbols.items);
    tit_drop(symbols.counts);
    tit_drop(scratch);
    return ok;
}

static uint64_t length_of(const tit_bits *bits) {
    return (uint64_t)bits->len * 8U + bits->count;
}

bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     tit_patch_alpha alpha) {
    patch_numbers numbers = {0};
    tit_bits usual = {0};
    tit_bits other = {0};
    size_t places = 0;
    for (uint32_t i = 0; i < count; ++i) {
        places += patches[i].count;
    }
    bool ok = list_numbers(&numbers, patches, count, spots, alpha) && put_prefix_list(&usual, &numbers);
    const bool has_copies = ok && may_copy(&numbers, places);
    const bool has_other = has_copies || numbers.count <= SHORT_LIST;
    ok = ok && (!has_other || put_other_list(&other, pool, &numbers, has_copies));
    ok = ok && tit_put_bits(out, (has_other && length_of(&other) < length_of(&usual)) ? &other : &usual);
    tit_drop(usual.data);
    tit_drop(other.data);
    tit_drop(numbers.values);
    tit_drop(numbers.contexts);
    return ok;
}
