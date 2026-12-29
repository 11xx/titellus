#include "ac_read.h"

#include <string.h>

#include "cpu.h"

enum {
    USUAL_CONTEXTS = 15,
    ORDER_CONTEXTS = 8,
    MOST_GROUPED = 64, /* contexts that thresholds may make */
    MOST_SUM = 8 * TIJ_MOST_VALUE, /* of a coefficient before what follows from luma is added */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

static titellus_status fault(const tit_in *in) {
    return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
}

/* Reads which code each context has, for a list without codes of its own behind it. */
static titellus_status read_map(tit_guard *guard, tit_in *in, uint32_t size, uint8_t *map, uint32_t *count) {
    *count = 1;
    memset(map, 0, size);
    if (tit_in_flag(in)) {
        const uint32_t width = tit_in_read(in, 2U);
        for (uint32_t i = 0; i < size; ++i) {
            map[i] = (uint8_t)tit_in_read(in, width);
        }
    } else {
        const bool moves = tit_in_flag(in);
        tit_codes codes;
        tit_symbols symbols;
        titellus_status status = tit_codes_read(guard, in, 1U, &codes);
        if (status != TITELLUS_OK) {
            return status;
        }
        status = tit_symbols_open(guard, &codes, in, 0U, size, false, &symbols);
        uint8_t order[256];
        for (uint32_t i = 0; i < 256U; ++i) {
            order[i] = (uint8_t)i;
        }
        for (uint32_t i = 0; i < size && status == TITELLUS_OK; ++i) {
            const uint32_t value = tit_symbols_read(&symbols, 0U, in);
            if (value > 255U || tit_in_failed(in)) {
                status = fault(in);
                break;
            }
            map[i] = moves ? order[value] : (uint8_t)value;
            if (moves) {
                memmove(order + 1, order, value);
                order[0] = map[i];
            }
        }
        if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
            status = fault(in);
        }
        tit_symbols_close(guard, &symbols);
        tit_codes_close(guard, &codes);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    bool is_used[256] = {false};
    for (uint32_t i = 0; i < size; ++i) {
        is_used[map[i]] = true;
        *count = (map[i] >= *count) ? map[i] + 1U : *count;
    }
    for (uint32_t i = 0; i < *count; ++i) {
        if (!is_used[i]) {
            return fault(in);
        }
    }
    return TITELLUS_OK;
}

titellus_status tij_ac_read_contexts(tit_guard *guard, tit_in *in, tij_block_contexts *b) {
    static const tit_u32 quant_field = {.offset = {0U, 4U, 12U, 44U}, .bits = {2U, 3U, 5U, 8U}};
    *b = (tij_block_contexts){.low_contexts = 1U, .count = USUAL_CONTEXTS};
    if (tit_in_flag(in)) {
        b->of[0][0] = 7;
        b->of[2][0] = 7;
        return TITELLUS_OK;
    }
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        b->threshold_count[c] = tit_in_read(in, 4U);
        for (uint32_t i = 0; i < b->threshold_count[c]; ++i) {
            b->thresholds[c][i] = tit_unpack_signed(tit_in_read_u32(in, &tij_threshold_field));
        }
        b->low_contexts *= b->threshold_count[c] + 1U;
    }
    /* Blocks of a JPEG all have the least quantisation, which no threshold is below. */
    const uint32_t quants = tit_in_read(in, 4U);
    for (uint32_t i = 0; i < quants; ++i) {
        tit_in_read_u32(in, &quant_field);
    }
    const uint32_t each = (quants + 1U) * b->low_contexts;
    if (each > MOST_GROUPED || tit_in_failed(in)) {
        return fault(in);
    }
    uint8_t map[TIJ_CHANNELS * TIJ_BLOCK_KINDS * MOST_GROUPED];
    const titellus_status status = read_map(guard, in, TIJ_CHANNELS * TIJ_BLOCK_KINDS * each, map, &b->count);
    if (status != TITELLUS_OK) {
        return status;
    }
    for (uint32_t i = 0; i < TIJ_CHANNELS; ++i) {
        memcpy(b->of[tij_channel_order[i]], map + (size_t)i * TIJ_BLOCK_KINDS * each, b->low_contexts);
    }
    return (b->count <= TIJ_BLOCK_CONTEXTS) ? TITELLUS_OK : TITELLUS_DAMAGED;
}

/* Reads an order that is given by the rank of each place among those that are left. */
static bool read_order(tit_in *in, tit_symbols *symbols, uint8_t *order) {
    uint8_t left[TIJ_COEFFICIENTS];
    memcpy(left, tij_natural_order, sizeof left);
    const uint32_t end = tit_symbols_read(symbols, ORDER_CONTEXTS - 1U, in) + 1U;
    if (end > TIJ_COEFFICIENTS) {
        return false;
    }
    uint32_t last = 0;
    for (uint32_t i = 1; i < end; ++i) {
        const uint32_t width = (last == 0U) ? 0U : 32U - (uint32_t)__builtin_clz(last);
        last = tit_symbols_read(symbols, (width < ORDER_CONTEXTS) ? width : ORDER_CONTEXTS - 1U, in);
        if (last >= TIJ_COEFFICIENTS - i) {
            return false;
        }
        const uint8_t place = left[i + last];
        memmove(left + i + 1U, left + i, last);
        left[i] = place;
    }
    memcpy(order, left, sizeof left);
    return true;
}

titellus_status tij_ac_read_pass(tit_guard *guard, tit_in *in, const tij_ac_frame *frame, tij_ac_pass *pass) {
    const uint32_t orders = tit_in_read_u32(in, &tij_orders_field);
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        memcpy(pass->orders[c], tij_natural_order, sizeof tij_natural_order);
    }
    if (orders > 1U) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED; /* for blocks of other sizes */
    }
    if (orders == 1U) {
        tit_codes codes;
        tit_symbols symbols;
        titellus_status status = tit_codes_read(guard, in, ORDER_CONTEXTS, &codes);
        if (status != TITELLUS_OK) {
            return status;
        }
        status = tit_symbols_open(guard, &codes, in, 0U, UINT64_MAX, false, &symbols);
        for (uint32_t c = 0; c < TIJ_CHANNELS && status == TITELLUS_OK; ++c) {
            status = read_order(in, &symbols, pass->orders[c]) ? TITELLUS_OK : fault(in);
        }
        if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
            status = fault(in);
        }
        tit_symbols_close(guard, &symbols);
        tit_codes_close(guard, &codes);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return tit_codes_read(guard, in, frame->sets * frame->contexts.count * TIJ_CONTEXTS, &pass->codes);
}

/* Reads one block. False when it has more coefficients than there are, or one that is far too large for a JPEG. */
static ALWAYS_INLINE bool read_block(tit_symbols *s, tit_in *in, const uint8_t *map, const uint8_t *order,
                                     uint32_t shift, uint32_t count, int16_t *block, bool copies) {
    uint32_t before_is_set = (count > TIJ_COEFFICIENTS / 16U) ? 0U : 1U;
    uint32_t wrong = 0;
    for (uint32_t k = 1; count > 0U; ++k) {
        if (count > TIJ_COEFFICIENTS - k) { /* more than there are places, for which no context stands */
            return false;
        }
        const uint32_t value = tit_symbols_next(s, map[tij_value_context(count, k, before_is_set)], in, copies);
        before_is_set = (uint32_t)(value != 0U);
        count -= before_is_set;
        const int32_t sum = block[order[k]] + tit_unpack_signed(value & 0xFFFFU) * (1 << shift);
        wrong |= (uint32_t)(sum > MOST_SUM) | (uint32_t)(sum < -MOST_SUM) | value >> 16U;
        block[order[k]] = (int16_t)sum;
    }
    return wrong == 0U;
}

/* What reading a group needs beside the frame. */
typedef struct group_walk {
    tit_symbols symbols;
    const uint8_t *map; /* of the set of codes that the group uses */
    uint32_t left; /* in blocks */
    uint32_t top;
    uint32_t columns;
    uint32_t rows;
    uint8_t counts[TIJ_CHANNELS][TIJ_GROUP_BLOCKS][TIJ_GROUP_BLOCKS];
} group_walk;

static ALWAYS_INLINE titellus_status read_blocks(tit_guard *guard, tit_in *from, const tij_ac_frame *f,
                                                 const tij_ac_pass *pass, group_walk *w, bool copies) {
    const uint32_t contexts = f->contexts.count;
    tit_in in = *from; /* copies that can stay in registers */
    tit_symbols symbols = w->symbols;
    for (uint32_t y = 0; y < w->rows; ++y) {
        const uint8_t *low = f->low + (size_t)(w->top + y) * f->columns + w->left;
        for (uint32_t x = 0; x < w->columns; ++x) {
            for (uint32_t i = 0; i < TIJ_CHANNELS; ++i) {
                const uint32_t c = tij_channel_order[i];
                const uint32_t shift_x = f->shifts.x[c];
                const uint32_t shift_y = f->shifts.y[c];
                const uint32_t cx = x >> shift_x;
                const uint32_t cy = y >> shift_y;
                if (cx << shift_x != x || cy << shift_y != y) {
                    continue;
                }
                const uint32_t block_context = f->contexts.of[c][low[x]];
                uint8_t *here = w->counts[c][cy];
                const uint32_t guess = tij_guess_count((cy > 0U) ? w->counts[c][cy - 1U] : NULL, here, cx);
                const uint32_t code = w->map[tij_count_context(guess) * contexts + block_context];
                const uint32_t count = tit_symbols_next(&symbols, code, &in, copies);
                tij_component *p = f->components[c];
                if (count >= TIJ_COEFFICIENTS || (p == NULL && count > 0U)) {
                    return fault(&in);
                }
                here[cx] = (uint8_t)count;
                if (count == 0U) {
                    continue;
                }
                const size_t row = (w->top >> shift_y) + cy;
                int16_t *block = p->blocks + (row * p->columns + (w->left >> shift_x) + cx) * TIJ_COEFFICIENTS;
                const uint8_t *map = w->map + contexts * TIJ_COUNT_CONTEXTS + block_context * TIJ_VALUE_CONTEXTS;
                if (!read_block(&symbols, &in, map, pass->orders[c], pass->shift, count, block, copies)) {
                    return fault(&in);
                }
            }
        }
        if (tit_in_failed(&in)) {
            return tit_in_fault(&in);
        }
    }
    if (!tit_symbols_ended(&symbols)) {
        return TITELLUS_DAMAGED;
    }
    *from = in;
    return tit_guard_spend(guard, 0U) ? TITELLUS_OK : tit_guard_status(guard);
}

static __attribute__((noinline)) titellus_status read_plain(tit_guard *guard, tit_in *in, const tij_ac_frame *f,
                                                            const tij_ac_pass *pass, group_walk *w) {
    return read_blocks(guard, in, f, pass, w, false);
}

#if TIT_X86
TIT_AVX2 static titellus_status read_plain_avx2(tit_guard *guard, tit_in *in, const tij_ac_frame *f,
                                                const tij_ac_pass *pass, group_walk *w) {
    return read_blocks(guard, in, f, pass, w, false);
}
#endif

static __attribute__((noinline)) titellus_status read_copies(tit_guard *guard, tit_in *in, const tij_ac_frame *f,
                                                             const tij_ac_pass *pass, group_walk *w) {
    return read_blocks(guard, in, f, pass, w, true);
}

titellus_status tij_ac_read_group(tit_guard *guard, tit_in *in, const tij_ac_frame *f, const tij_ac_pass *pass,
                                  uint32_t group) {
    const uint32_t across = tij_divide_up(f->columns, TIJ_GROUP_BLOCKS);
    const uint32_t set = tit_in_read(in, tij_ceil_log2(f->sets));
    if (set >= f->sets) {
        return fault(in);
    }
    group_walk w;
    w.map = pass->codes.map + (size_t)set * f->contexts.count * TIJ_CONTEXTS;
    w.left = group % across * TIJ_GROUP_BLOCKS;
    w.top = group / across * TIJ_GROUP_BLOCKS;
    w.columns = (f->columns - w.left < TIJ_GROUP_BLOCKS) ? f->columns - w.left : TIJ_GROUP_BLOCKS;
    w.rows = (f->rows - w.top < TIJ_GROUP_BLOCKS) ? f->rows - w.top : TIJ_GROUP_BLOCKS;
    const uint64_t most = (uint64_t)TIJ_CHANNELS * TIJ_COEFFICIENTS * w.columns * w.rows;
    titellus_status status = tit_symbols_open(guard, &pass->codes, in, 0U, most, false, &w.symbols);
    if (status == TITELLUS_OK) {
        if (pass->codes.copies) {
            status = read_copies(guard, in, f, pass, &w);
#if TIT_X86
        } else if (tit_cpu_has_avx2()) {
            status = read_plain_avx2(guard, in, f, pass, &w);
#endif
        } else {
            status = read_plain(guard, in, f, pass, &w);
        }
    }
    tit_symbols_close(guard, &w.symbols);
    return status;
}
