#include "dc_write.h"

#include <stdatomic.h>

#include "memory.h"
#include "read_weighted.h"

enum {
    ERROR_CLASSES = 28, /* of the largest error nearby that the weighted predictor made */
    DC_CONTEXTS = TIJ_CHANNELS * ERROR_CLASSES,
    QUANT_CONTEXT = DC_CONTEXTS, /* for tables of quantisation */
    FACTORS_CONTEXT, /* for factors between channels */
    BLOCKS_CONTEXT, /* and for what is told of the blocks, which is always 0 */
    CONTEXTS,
    STREAM_FRONT = 3, /* a stream with the tree of the frame, the usual weights and no transforms, in four bits */
};

static_assert((int)CONTEXTS <= (int)TIT_MAX_CONTEXTS, "each context has a number");

static const tit_uint_config number_config = {.split = 4, .msb = 1, .lsb = 0};

/* A class ends with each of these errors, which are in eighths. */
static const int16_t class_ends[ERROR_CLASSES - 1] = {
    -500, -260, -160, -100, -63, -47, -31, -23, -15, -10, -6,  -3,  -1,  0,
    2,    5,    9,    14,   22,  30,  46,  62,  99,  159, 259, 380, 499,
};

/* The channels in the order in which their lowest frequencies come. */
static const uint8_t plane_channels[TIJ_CHANNELS] = {1, 0, 2};

static uint32_t class_of(int32_t error) {
    uint32_t low = 0;
    uint32_t high = ERROR_CLASSES - 1;
    while (low < high) {
        const uint32_t middle = (low + high) / 2U;
        if (error > class_ends[middle]) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low;
}

uint32_t tij_low_group_count(const tij_channels *ch) {
    return tij_divide_up(ch->columns, TIJ_LOW_GROUP_BLOCKS) * tij_divide_up(ch->rows, TIJ_LOW_GROUP_BLOCKS);
}

/*
 * Asks for the class of an error, from the first class up to but without the end. leaves holds one for each code, so
 * that questions whose answers do not matter are left out.
 */
static uint32_t ask_class(tit_tree *tree, const uint8_t *codes, const uint32_t *leaves, uint32_t first, uint32_t end) {
    if (end - first == 1U) {
        return leaves[codes[first]];
    }
    const uint32_t middle = (first + end) / 2U;
    const uint32_t below = ask_class(tree, codes, leaves, first, middle);
    const uint32_t above = ask_class(tree, codes, leaves, middle, end);
    return tit_ask(tree, TIT_WEIGHTED_ERROR, class_ends[middle - 1U], below, above);
}

static void make_tree(tit_tree *t, const tit_codes *codes, uint32_t low_groups, bool has_factors) {
    t->count = 0;
    const uint32_t root = tit_add_question(t, TIT_STREAM, (int32_t)low_groups);
    const uint32_t rest = tit_add_question(t, TIT_STREAM, (int32_t)(3U * low_groups));
    const uint32_t blocks = tit_add_leaf(t, TIT_PREDICT_ZERO, 0, codes->map[BLOCKS_CONTEXT]);
    const uint32_t factors = tit_add_leaf(t, TIT_PREDICT_LEFT, 0, codes->map[FACTORS_CONTEXT]);
    const uint32_t about = has_factors ? tit_ask(t, TIT_CHANNEL, 1, factors, blocks) : blocks;
    const uint32_t quants = tit_add_leaf(t, TIT_PREDICT_LEFT, 0, codes->map[QUANT_CONTEXT]);
    uint32_t leaves[TIT_MAX_CONTEXTS];
    for (uint32_t i = 0; i < codes->count; ++i) {
        leaves[i] = tit_add_leaf(t, TIT_PREDICT_WEIGHTED, 0, (uint8_t)i);
    }
    uint32_t planes = ask_class(t, codes->map + (size_t)2U * ERROR_CLASSES, leaves, 0U, ERROR_CLASSES);
    for (uint32_t p = 2; p-- > 0U;) {
        const uint32_t own = ask_class(t, codes->map + (size_t)p * ERROR_CLASSES, leaves, 0U, ERROR_CLASSES);
        planes = tit_ask(t, TIT_CHANNEL, (int32_t)p, own, planes);
    }
    t->nodes[root].data.question.below = (uint16_t)planes;
    t->nodes[root].data.question.above = (uint16_t)rest;
    t->nodes[rest].data.question.below = (uint16_t)about;
    t->nodes[rest].data.question.above = (uint16_t)quants;
}

/* A plane of the lowest frequencies in one group. */
typedef struct dc_plane {
    int32_t *data;
    uint32_t width;
    uint32_t height;
} dc_plane;

static tit_near near_at(const dc_plane *p, uint32_t x, uint32_t y) {
    const int32_t *row = p->data + (size_t)y * p->width + x;
    const int32_t *up = row - ((y > 0U) ? p->width : 0U);
    tit_near n;
    n.left = (x > 0U) ? row[-1] : (y > 0U) ? up[0] : 0;
    n.up = (y > 0U) ? up[0] : n.left;
    n.up_left = (x > 0U && y > 0U) ? up[-1] : n.left;
    n.up_right = (x + 1U < p->width && y > 0U) ? up[1] : n.up;
    n.up_right_right = (x + 2U < p->width && y > 0U) ? up[2] : n.up_right;
    n.up_up = (y > 1U) ? *(up - p->width) : n.up;
    n.left_left = (x > 1U) ? row[-2] : n.left;
    return n;
}

static bool code_plane(tit_guard *guard, const dc_plane *p, uint32_t plane, tit_symbols *symbols) {
    static const tit_weights weights = {
        .up_share = 16, .left_share = 10, .mixed_shares = {7, 7, 7, 0, 0}, .most = {13U, 12U, 12U, 12U}};
    tit_weighted w;
    if (!tit_symbols_reserve(symbols, (size_t)p->width * p->height) ||
        tit_weighted_open(guard, &weights, p->width, &w) != TITELLUS_OK) {
        return false;
    }
    for (uint32_t y = 0; y < p->height; ++y) {
        tit_weighted_next_row(&w);
        for (uint32_t x = 0; x < p->width; ++x) {
            const tit_near near = near_at(p, x, y);
            const int32_t value = p->data[(size_t)y * p->width + x];
            int32_t error;
            const int32_t guess = (int32_t)tit_weighted_predict(&w, x, &near, &error);
            tit_weighted_learn(&w, x, value);
            tit_push(symbols, plane * ERROR_CLASSES + class_of(error), number_config, tit_pack_signed(value - guess));
        }
    }
    tit_weighted_close(guard, &w);
    return true;
}

static bool code_group(const tij_dc *dc, uint32_t group, tit_symbols *symbols) {
    const tij_channels *ch = dc->channels;
    const uint32_t across = tij_divide_up(ch->columns, TIJ_LOW_GROUP_BLOCKS);
    const uint32_t left = group % across * TIJ_LOW_GROUP_BLOCKS;
    const uint32_t top = group / across * TIJ_LOW_GROUP_BLOCKS;
    const uint32_t columns = (ch->columns - left < TIJ_LOW_GROUP_BLOCKS) ? ch->columns - left : TIJ_LOW_GROUP_BLOCKS;
    const uint32_t rows = (ch->rows - top < TIJ_LOW_GROUP_BLOCKS) ? ch->rows - top : TIJ_LOW_GROUP_BLOCKS;
    tit_guard guard;
    tit_guard_init(&guard, SIZE_MAX, NULL);
    guard.is_brief = true;
    dc_plane p = {.data = tit_new((size_t)columns * rows * sizeof *p.data)};
    bool ok = p.data != NULL;
    for (uint32_t plane = 0; ok && plane < TIJ_CHANNELS; ++plane) {
        const uint32_t c = plane_channels[plane];
        const uint32_t shift_x = ch->shifts.x[c];
        const uint32_t shift_y = ch->shifts.y[c];
        p.width = columns >> shift_x;
        p.height = rows >> shift_y;
        for (uint32_t y = 0; y < p.height; ++y) {
            for (uint32_t x = 0; x < p.width; ++x) {
                p.data[(size_t)y * p.width + x] = tij_dc_at(ch, c, left + (x << shift_x), top + (y << shift_y));
            }
        }
        ok = code_plane(&guard, &p, plane, symbols);
    }
    tit_drop(p.data);
    return ok;
}

/* Lists the factors of the tiles of a group. */
static bool code_factors(const tij_dc *dc, uint32_t group, tit_symbols *symbols) {
    enum { TILES = TIJ_LOW_GROUP_BLOCKS / TIJ_TILE_BLOCKS };
    const tij_factors *f = dc->factors;
    const uint32_t across = tij_divide_up(f->columns, TILES);
    const uint32_t left = group % across * TILES;
    const uint32_t top = group / across * TILES;
    const uint32_t columns = (f->columns - left < TILES) ? f->columns - left : TILES;
    const uint32_t rows = (f->rows - top < TILES) ? f->rows - top : TILES;
    if (!tit_symbols_reserve(symbols, (size_t)columns * rows * 2U)) {
        return false;
    }
    for (uint32_t c = 0; c < TIJ_CHANNELS; c += 2U) {
        for (uint32_t y = 0; y < rows; ++y) {
            const int8_t *row = f->of[c] + (size_t)(top + y) * f->columns + left;
            for (uint32_t x = 0; x < columns; ++x) {
                const int32_t guess = (x > 0U) ? row[x - 1U] : (y > 0U) ? *(row - f->columns) : 0;
                tit_push(symbols, FACTORS_CONTEXT, number_config, tit_pack_signed(row[x] - guess));
            }
        }
    }
    return true;
}

/* The tables come as pictures of 8 by 8, turned like all blocks. */
static bool code_quants(tij_dc *dc) {
    tit_symbols *symbols = &dc->quants;
    if (!tit_symbols_reserve(symbols, (size_t)TIJ_CHANNELS * TIJ_COEFFICIENTS)) {
        return false;
    }
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        uint16_t table[TIJ_COEFFICIENTS];
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            table[tij_zigzag[i] % 8U * 8U + tij_zigzag[i] / 8U] = dc->channels->quants[c][i];
        }
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            const int32_t guess = (i % 8U > 0U) ? table[i - 1U] : (i > 0U) ? table[i - 8U] : 0;
            tit_push(symbols, QUANT_CONTEXT, number_config, tit_pack_signed((int32_t)table[i] - guess));
        }
    }
    return true;
}

typedef struct dc_work {
    tij_dc *dc;
    tit_counts *counts; /* for each thread that adds some */
    uint32_t sums;
    _Atomic bool failed;
} dc_work;

static void code_piece(void *context, uint32_t worker, uint32_t index) {
    dc_work *w = context;
    tit_symbols *symbols = &w->dc->groups_of[index];
    symbols->counts = &w->counts[tit_pool_sum_of(w->sums, w->dc->groups, worker, index)];
    tit_symbols *factors = &w->dc->factors_of[index];
    factors->counts = symbols->counts;
    if (!code_group(w->dc, index, symbols) || (w->dc->factors->of[0] != NULL && !code_factors(w->dc, index, factors))) {
        atomic_store(&w->failed, true);
    }
}

bool tij_dc_open(tij_dc *dc, tit_pool *pool, const tij_channels *channels, const tij_factors *factors) {
    dc->channels = channels;
    dc->factors = factors;
    dc->groups = tij_low_group_count(channels);
    dc->groups_of = tit_new_zeroed(dc->groups, sizeof *dc->groups_of);
    dc->factors_of = tit_new_zeroed(dc->groups, sizeof *dc->factors_of);
    dc->quants = (tit_symbols){0};
    dc->codes = (tit_codes){0};
    dc_work w = {.dc = dc, .sums = tit_pool_sums(pool, dc->groups)};
    w.counts = tit_new_zeroed(w.sums, sizeof *w.counts);
    dc->counts = w.counts;
    if (dc->groups_of == NULL || dc->factors_of == NULL || w.counts == NULL) {
        return false;
    }
    tit_pool_run(pool, dc->groups, code_piece, &w);
    for (uint32_t i = 1; i < w.sums; ++i) {
        tit_add_counts(&w.counts[0], &w.counts[i], CONTEXTS);
    }
    /* All that is told of the blocks is 0. A code that knows nothing else takes no bits for it. */
    w.counts[0].of[BLOCKS_CONTEXT][0] = 1U;
    dc->quants.counts = w.counts;
    if (atomic_load(&w.failed) || !code_quants(dc) || !tit_group_contexts(&dc->codes, w.counts, CONTEXTS, true)) {
        return false;
    }
    make_tree(&dc->tree, &dc->codes, dc->groups, factors->of[0] != NULL);
    return true;
}

void tij_dc_close(tij_dc *dc) {
    for (uint32_t i = 0; dc->groups_of != NULL && i < dc->groups; ++i) {
        tit_drop(dc->groups_of[i].items);
    }
    for (uint32_t i = 0; dc->factors_of != NULL && i < dc->groups; ++i) {
        tit_drop(dc->factors_of[i].items);
    }
    tit_drop(dc->groups_of);
    tit_drop(dc->factors_of);
    tit_drop(dc->counts);
    tit_drop(dc->quants.items);
    tit_free_codes(&dc->codes);
}

bool tij_dc_put_codes(tij_dc *dc, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    uint8_t *leaf_codes = tit_new(TIT_TREE_LEAVES);
    uint32_t leaves = 0;
    if (leaf_codes == NULL || !tit_bits_reserve(out, 16U)) {
        tit_drop(leaf_codes);
        return false;
    }
    tit_put(out, 1U, 1U); /* there is a tree that streams may use */
    bool ok = tit_put_tree(out, &dc->tree, leaf_codes, &leaves, scratch);
    const tit_stream_kind kind = {.map = leaf_codes, .contexts = leaves, .config = number_config};
    ok = ok && tit_put_codes(out, pool, &dc->codes, dc->counts, CONTEXTS, &kind, scratch);
    tit_drop(leaf_codes);
    return ok;
}

bool tij_dc_put_group(const tij_dc *dc, uint32_t group, tit_bits *out) {
    const tij_channels *ch = dc->channels;
    const uint32_t across = tij_divide_up(ch->columns, TIJ_LOW_GROUP_BLOCKS);
    const uint32_t left = group % across * TIJ_LOW_GROUP_BLOCKS;
    const uint32_t top = group / across * TIJ_LOW_GROUP_BLOCKS;
    const uint32_t columns = (ch->columns - left < TIJ_LOW_GROUP_BLOCKS) ? ch->columns - left : TIJ_LOW_GROUP_BLOCKS;
    const uint32_t rows = (ch->rows - top < TIJ_LOW_GROUP_BLOCKS) ? ch->rows - top : TIJ_LOW_GROUP_BLOCKS;
    if (!tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, 0U, 2U); /* no finer steps than those of the frame */
    tit_put(out, STREAM_FRONT, 4U);
    if (!tit_put_symbols(out, &dc->codes, &dc->groups_of[group]) || !tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, columns * rows - 1U, tij_ceil_log2(columns * rows)); /* each block stands for itself */
    tit_put(out, STREAM_FRONT, 4U);
    return tit_put_symbols(out, &dc->codes, &dc->factors_of[group]); /* the zeros behind them take no bits */
}

bool tij_dc_put_quants(const tij_dc *dc, tit_bits *out) {
    enum { RAW = 7, OTHER_TABLES = 16 };
    if (!tit_bits_reserve(out, 32U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not those that the format proposes, at least not the first one */
    tit_put(out, RAW, 3U);
    tit_put(out, TIJ_QUANT_UNIT, 16U);
    tit_put(out, STREAM_FRONT, 4U);
    if (!tit_put_symbols(out, &dc->codes, &dc->quants) || !tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, 0U, 3U * OTHER_TABLES);
    return true;
}
