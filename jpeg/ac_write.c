#include "ac_write.h"

#include <stdatomic.h>

#include "block_mask.h"
#include "cluster.h"
#include "map_write.h"
#include "memory.h"

enum {
    LOG_TOKENS = 6,
    MOST_SYMBOLS = TIJ_CHANNELS * TIJ_GROUP_BLOCKS * TIJ_GROUP_BLOCKS * TIJ_COEFFICIENTS,
    SAMPLES = 1 << 14, /* blocks of a channel that say in which order to write its coefficients */
    FEW_BLOCKS = 512, /* that are not worth an order of their own */
    ORDER_CONTEXTS = 8,
    LOW_CLASSES = 8, /* of luma, and half as many for each other channel */
    SMALL_CLASSES = 4, /* the same for a small picture */
    SMALL_PICTURE = 16384, /* blocks */
    TINY_PICTURE = 1024,
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

static const tit_uint_config value_config = {.split = 4, .msb = 2, .lsb = 0};

/* One group: where it lies, and the counts of coefficients in it. */
typedef struct group_walk {
    const tij_ac *ac;
    uint32_t left; /* in blocks */
    uint32_t top;
    uint32_t columns;
    uint32_t rows;
    uint8_t counts[TIJ_CHANNELS][TIJ_GROUP_BLOCKS][TIJ_GROUP_BLOCKS];
} group_walk;

static uint32_t group_columns(const tij_channels *ch) {
    return tij_divide_up(ch->columns, TIJ_GROUP_BLOCKS);
}

static uint32_t group_count(const tij_channels *ch) {
    return group_columns(ch) * tij_divide_up(ch->rows, TIJ_GROUP_BLOCKS);
}

static void open_walk(group_walk *w, const tij_ac *ac, uint32_t group) {
    const tij_channels *ch = ac->channels;
    const uint32_t across = group_columns(ch);
    w->ac = ac;
    w->left = group % across * TIJ_GROUP_BLOCKS;
    w->top = group / across * TIJ_GROUP_BLOCKS;
    w->columns = (ch->columns - w->left < TIJ_GROUP_BLOCKS) ? ch->columns - w->left : TIJ_GROUP_BLOCKS;
    w->rows = (ch->rows - w->top < TIJ_GROUP_BLOCKS) ? ch->rows - w->top : TIJ_GROUP_BLOCKS;
}

/* Where the numbers of a walk go: they are counted, or listed with their codes. */
typedef struct number_sink {
    uint32_t *counts; /* TIJ_TOKENS for each context, or null */
    tit_symbol *next;
    const uint8_t *map;
} number_sink;

static ALWAYS_INLINE void put_number(number_sink *s, uint32_t context, uint32_t value) {
    const tit_token t = tit_tokenize(value_config, value);
    if (s->counts != NULL) {
        s->counts[(size_t)context * TIJ_TOKENS + t.token] += 1U;
        return;
    }
    const uint32_t tag = t.extra_bits | t.token << TIT_TOKEN_SHIFT | (uint32_t)s->map[context] << TIT_CONTEXT_SHIFT;
    *s->next++ = (tit_symbol){.extra = t.extra, .tag = tag};
}

static ALWAYS_INLINE void walk_block(number_sink *s, const tij_ac *ac, uint32_t c, uint32_t block_context,
                                     uint32_t guess, const int16_t *block, uint32_t count) {
    const uint32_t contexts = ac->contexts.count;
    put_number(s, tij_count_context(guess) * contexts + block_context, count);
    const uint32_t first = contexts * TIJ_COUNT_CONTEXTS + block_context * TIJ_VALUE_CONTEXTS;
    const uint8_t *order = ac->orders[c];
    uint32_t before_is_set = (count > TIJ_COEFFICIENTS / 16U) ? 0U : 1U;
    for (uint32_t k = 1; count > 0U; ++k) {
        const int32_t value = block[order[k]];
        put_number(s, first + tij_value_context(count, k, before_is_set), tit_pack_signed(value));
        before_is_set = (uint32_t)(value != 0);
        count -= before_is_set;
    }
}

static ALWAYS_INLINE void walk_group(group_walk *w, number_sink *s) {
    const tij_ac *ac = w->ac;
    const tij_channels *ch = ac->channels;
    static const int16_t empty[TIJ_COEFFICIENTS] = {0};
    for (uint32_t y = 0; y < w->rows; ++y) {
        for (uint32_t x = 0; x < w->columns; ++x) {
            uint32_t low = 0;
            if (ac->contexts.low_contexts > 1U) {
                int32_t dc[TIJ_CHANNELS];
                for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
                    dc[c] = tij_dc_at(ch, c, w->left + x, w->top + y);
                }
                low = tij_low_context(&ac->contexts, dc);
            }
            for (uint32_t i = 0; i < TIJ_CHANNELS; ++i) {
                const uint32_t c = tij_channel_order[i];
                const uint32_t shift_x = ch->shifts.x[c];
                const uint32_t shift_y = ch->shifts.y[c];
                const uint32_t cx = x >> shift_x;
                const uint32_t cy = y >> shift_y;
                if (cx << shift_x != x || cy << shift_y != y) {
                    continue;
                }
                const tij_component *p = ch->components[c];
                const int16_t *block = empty;
                if (p != NULL) {
                    const size_t row = (w->top >> shift_y) + cy;
                    block = p->blocks + (row * p->columns + (w->left >> shift_x) + cx) * TIJ_COEFFICIENTS;
                }
                const uint32_t count = (uint32_t)__builtin_popcountll(tij_block_mask(block) & ~UINT64_C(1));
                uint8_t *here = w->counts[c][cy];
                const uint32_t guess = tij_guess_count((cy > 0U) ? w->counts[c][cy - 1U] : NULL, here, cx);
                here[cx] = (uint8_t)count;
                walk_block(s, ac, c, ac->contexts.of[c][low], guess, block, count);
            }
        }
    }
}

static ALWAYS_INLINE void count_any(group_walk *w, uint32_t *counts) {
    number_sink s = {.counts = counts};
    walk_group(w, &s);
}

static ALWAYS_INLINE size_t list_any(group_walk *w, const uint8_t *map, tit_symbol *symbols) {
    number_sink s = {.next = symbols, .map = map};
    walk_group(w, &s);
    return (size_t)(s.next - symbols);
}

#if TIT_X86
TIT_AVX2 static void count_avx2(group_walk *w, uint32_t *counts) {
    count_any(w, counts);
}

TIT_AVX2 static size_t list_avx2(group_walk *w, const uint8_t *map, tit_symbol *symbols) {
    return list_any(w, map, symbols);
}
#endif

static void count_group(group_walk *w, uint32_t *counts) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        count_avx2(w, counts);
        return;
    }
#endif
    count_any(w, counts);
}

static size_t list_group(group_walk *w, const uint8_t *map, tit_symbol *symbols) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return list_avx2(w, map, symbols);
    }
#endif
    return list_any(w, map, symbols);
}

/* Finds thresholds for the DC of luma that make classes of about the same size. */
static void choose_contexts(tij_ac *ac) {
    enum { RANGE = 4096 };
    const tij_channels *ch = ac->channels;
    tij_block_contexts *b = &ac->contexts;
    const tij_component *luma = ch->components[1];
    const size_t blocks = (size_t)luma->columns * luma->rows;
    uint32_t counts[RANGE] = {0};
    for (size_t i = 0; i < blocks; ++i) {
        counts[(uint32_t)(luma->blocks[i * TIJ_COEFFICIENTS] + RANGE / 2) & (RANGE - 1U)] += 1U;
    }
    const uint32_t classes = (blocks < TINY_PICTURE) ? 1U : (blocks < SMALL_PICTURE) ? SMALL_CLASSES : LOW_CLASSES;
    size_t below = 0;
    uint32_t found = 0;
    for (uint32_t v = 0; v < RANGE && found + 1U < classes; ++v) {
        below += counts[v];
        if (below * classes >= blocks * (found + 1U)) {
            b->thresholds[1][found++] = (int32_t)v - RANGE / 2 + ch->dc_offsets[1];
        }
    }
    b->threshold_count[1] = found;
    b->low_contexts = found + 1U;
    const uint32_t each = (b->low_contexts + 1U) / 2U; /* contexts of a channel beside luma */
    b->count = b->low_contexts + 2U * each;
    for (uint32_t i = 0; i < b->low_contexts; ++i) {
        b->of[1][i] = (uint8_t)i;
        b->of[0][i] = (uint8_t)(b->low_contexts + i / 2U);
        b->of[2][i] = (uint8_t)(b->low_contexts + each + i / 2U);
    }
}

/* Puts those places first that hold something most often. */
static void choose_order(tij_ac *ac, uint32_t c) {
    const tij_component *p = ac->channels->components[c];
    memcpy(ac->orders[c], tij_natural_order, sizeof tij_natural_order);
    const size_t blocks = (p != NULL) ? (size_t)p->columns * p->rows : 0U;
    if (blocks < FEW_BLOCKS) {
        return;
    }
    const size_t step = blocks / SAMPLES + 1U;
    uint32_t counts[TIJ_COEFFICIENTS] = {0};
    for (size_t i = 0; i < blocks; i += step) {
        uint64_t mask = tij_block_mask(p->blocks + i * TIJ_COEFFICIENTS);
        for (mask &= ~UINT64_C(1); mask != 0U; mask &= mask - 1U) {
            counts[__builtin_ctzll(mask)] += 1U;
        }
    }
    uint8_t *order = ac->orders[c];
    for (uint32_t i = 2; i < TIJ_COEFFICIENTS; ++i) {
        const uint8_t place = order[i];
        uint32_t at = i;
        for (; at > 1U && counts[order[at - 1U]] < counts[place]; --at) {
            order[at] = order[at - 1U];
        }
        order[at] = place;
    }
    ac->has_order[c] = memcmp(order, tij_natural_order, sizeof tij_natural_order) != 0;
}

typedef struct count_work {
    const tij_ac *ac;
    uint32_t sums;
    uint32_t groups;
    uint32_t *counts; /* for each thread that adds some */
    size_t size; /* of each */
    _Atomic bool failed;
} count_work;

static void count_piece(void *context, uint32_t worker, uint32_t index) {
    count_work *w = context;
    group_walk *walk = tit_new(sizeof *walk);
    if (walk == NULL) {
        atomic_store(&w->failed, true);
        return;
    }
    open_walk(walk, w->ac, index);
    count_group(walk, w->counts + tit_pool_sum_of(w->sums, w->groups, worker, index) * w->size);
    tit_drop(walk);
}

/* Counts all numbers in all contexts, and shares out the codes. */
static bool choose_codes(tij_ac *ac, tit_pool *pool) {
    const uint32_t contexts = ac->contexts.count * TIJ_CONTEXTS;
    count_work w = {.ac = ac, .groups = group_count(ac->channels), .size = (size_t)contexts * TIJ_TOKENS};
    w.sums = tit_pool_sums(pool, w.groups);
    w.counts = tit_new_zeroed(w.sums * w.size, sizeof *w.counts);
    uint32_t *sums = tit_new((size_t)TIJ_MOST_CODES * TIJ_TOKENS * sizeof *sums);
    ac->map = tit_new(contexts);
    bool ok = w.counts != NULL && sums != NULL && ac->map != NULL;
    if (ok) {
        tit_pool_run(pool, w.groups, count_piece, &w);
        for (uint32_t k = 1; k < w.sums; ++k) {
            for (size_t i = 0; i < w.size; ++i) {
                w.counts[i] += w.counts[k * w.size + i];
            }
        }
        ok = !atomic_load(&w.failed) && tij_cluster(w.counts, contexts, ac->map, sums, &ac->codes.count);
    }
    if (ok) {
        ac->codes.codes = tit_new(ac->codes.count * sizeof *ac->codes.codes);
        ac->sums = sums;
        sums = NULL;
        ok = ac->codes.codes != NULL;
        for (uint32_t i = 0; i < TIT_MAX_CONTEXTS; ++i) {
            ac->codes.map[i] = (uint8_t)((i < ac->codes.count) ? i : 0U);
        }
    }
    tit_drop(sums);
    tit_drop(w.counts);
    return ok;
}

bool tij_ac_open(tij_ac *ac, tit_pool *pool, const tij_channels *channels) {
    *ac = (tij_ac){.channels = channels};
    choose_contexts(ac);
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        choose_order(ac, c);
    }
    return choose_codes(ac, pool);
}

void tij_ac_close(tij_ac *ac) {
    tit_drop(ac->map);
    tit_drop(ac->sums);
    tit_free_codes(&ac->codes);
}

bool tij_ac_put_contexts(const tij_ac *ac, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    const tij_block_contexts *b = &ac->contexts;
    if (!tit_bits_reserve(out, 512U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not those that the format proposes */
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        tit_put(out, b->threshold_count[c], 4U);
        for (uint32_t i = 0; i < b->threshold_count[c]; ++i) {
            tit_put_u32(out, &tij_threshold_field, tit_pack_signed(b->thresholds[c][i]));
        }
    }
    tit_put(out, 0U, 4U); /* no thresholds for the quantisation of blocks */
    uint8_t map[TIJ_CHANNELS * TIJ_BLOCK_KINDS * TIJ_LOW_CONTEXTS] = {0};
    for (uint32_t i = 0; i < TIJ_CHANNELS; ++i) {
        memcpy(map + (size_t)i * TIJ_BLOCK_KINDS * b->low_contexts, b->of[tij_channel_order[i]], b->low_contexts);
    }
    return tij_map_write(map, TIJ_CHANNELS * TIJ_BLOCK_KINDS * b->low_contexts, out, pool, scratch);
}

/* Lists an order as the format does: each place by its rank among those that are left. */
static void list_order(const uint8_t *order, tit_symbols *symbols) {
    static const tit_uint_config config = {0};
    uint8_t ranks[TIJ_COEFFICIENTS] = {0};
    uint32_t end = 0;
    uint64_t left = UINT64_MAX - 1U; /* places of the natural order */
    for (uint32_t i = 1; i < TIJ_COEFFICIENTS; ++i) {
        uint32_t place = 0;
        while (tij_natural_order[place] != order[i]) {
            place += 1U;
        }
        ranks[i] = (uint8_t)__builtin_popcountll(left & ((UINT64_C(1) << place) - 1U));
        left &= ~(UINT64_C(1) << place);
        end = (ranks[i] != 0U) ? i : end;
    }
    tit_push(symbols, ORDER_CONTEXTS - 1U, config, end);
    uint32_t last = 0;
    for (uint32_t i = 1; i <= end; ++i) {
        const uint32_t width = (last == 0U) ? 0U : 32U - (uint32_t)__builtin_clz(last);
        tit_push(symbols, (width < ORDER_CONTEXTS) ? width : ORDER_CONTEXTS - 1U, config, ranks[i]);
        last = ranks[i];
    }
}

static bool put_orders(const tij_ac *ac, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    const bool any = ac->has_order[0] || ac->has_order[1] || ac->has_order[2];
    if (!tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put_u32(out, &tij_orders_field, any ? 1U : 0U);
    if (!any) {
        return true;
    }
    tit_symbols symbols = {.counts = tit_new_zeroed(1U, sizeof *symbols.counts)};
    tit_codes codes = {0};
    bool ok = symbols.counts != NULL && tit_symbols_reserve(&symbols, (size_t)TIJ_CHANNELS * TIJ_COEFFICIENTS);
    for (uint32_t c = 0; ok && c < TIJ_CHANNELS; ++c) {
        list_order(ac->orders[c], &symbols);
    }
    if (ok) {
        const tit_stream_kind kind = {.map = codes.map, .contexts = ORDER_CONTEXTS};
        ok = tit_group_contexts(&codes, symbols.counts, ORDER_CONTEXTS, false) &&
             tit_put_codes(out, pool, &codes, symbols.counts, ORDER_CONTEXTS, &kind, scratch) &&
             tit_put_symbols(out, &codes, &symbols);
    }
    tit_free_codes(&codes);
    tit_drop(symbols.items);
    tit_drop(symbols.counts);
    return ok;
}

bool tij_ac_put_codes(tij_ac *ac, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    const uint32_t contexts = ac->contexts.count * TIJ_CONTEXTS;
    if (!put_orders(ac, out, pool, scratch) || !tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* no copies */
    if (!tij_map_write(ac->map, contexts, out, pool, scratch) || !tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not prefix codes */
    tit_put(out, LOG_TOKENS - 5U, 2U);
    bool ok = true;
    for (uint32_t k = 0; ok && k < ac->codes.count; ++k) {
        ok = tit_put_uint_config(out, value_config, LOG_TOKENS);
    }
    for (uint32_t k = 0; ok && k < ac->codes.count; ++k) {
        ok = tit_put_ans_code(out, ac->sums + (size_t)k * TIJ_TOKENS, LOG_TOKENS, &ac->codes.codes[k]);
    }
    return ok;
}

bool tij_ac_put_groups(const tij_ac *ac, const uint32_t *groups, tit_bits *const *out, uint32_t count) {
    tit_symbols lists[TIT_STREAMS_AT_ONCE] = {0};
    const tit_symbols *list_of[TIT_STREAMS_AT_ONCE];
    group_walk *walk = tit_new(sizeof *walk);
    tit_symbol *items = tit_new((size_t)count * MOST_SYMBOLS * sizeof *items);
    bool ok = walk != NULL && items != NULL;
    for (uint32_t i = 0; ok && i < count; ++i) {
        open_walk(walk, ac, groups[i]);
        lists[i].items = items + (size_t)i * MOST_SYMBOLS;
        lists[i].count = list_group(walk, ac->map, lists[i].items);
        list_of[i] = &lists[i];
    }
    ok = ok && tit_put_streams(out, &ac->codes, list_of, count);
    tit_drop(items);
    tit_drop(walk);
    return ok;
}
