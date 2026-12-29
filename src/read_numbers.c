#include "read_numbers.h"

#include "cpu.h"
#include "read_cells.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    HALVES = TIT_MOST_LANES / TIT_LANES, /* readers that go side by side */
    WIDEST_GROUP = 256,
    MOST_LEFT = 15, /* limits of the left sample */
    NO_LIMIT = INT16_MAX,
    PLACES = 4, /* of a pixel */
    MOST_COLOURS = 1 << 14,
    MOST_PARTS = 32, /* of groups for which a tree says different things */
    MOST_CELLS = 1 << 16,
    /* A leaf: where the slots of its code start, the offset of its predictions, and what these are. */
    OFFSET_SHIFT = 16,
    OFFSET_BITS = 14,
    SIDE_BIT = 31, /* by the left sample, or with the other bit by the gradient */
    ABOVE_BIT = 30,
};

/* Where groups have their colours from. */
typedef enum palette_kind {
    PALETTE_SHARED = 0, /* one for all */
    PALETTE_OWN,
    PALETTE_PLACES, /* each lists places in the shared one */
} palette_kind;

/* What the tree says for some of the groups. */
typedef struct table_part {
    uint32_t stream; /* the first of its groups; it ends where the next part starts */
    uint32_t first; /* of its cells */
    tit_limit_list rows;
} table_part;

/* A tree on numbers as vectors want it. */
typedef struct table {
    uint32_t *cells;
    table_part *parts;
    uint32_t part_count;
    uint32_t row_size; /* cells for each level of the row */
    int32_t left_limits[MOST_LEFT][LANES]; /* pairs of 16 bits: the left sample lower and its slope higher */
    uint32_t left_count;
    int32_t left_sizes; /* what the levels of such a pair count for */
    uint16_t *left_levels; /* what each left sample counts for, up to and with left_last, which stands for the rest */
    uint32_t left_last;
    int16_t up_limits[TIT_MOST_LEVELS];
    uint32_t up_count;
    int16_t up_size;
    int16_t slope_limits[2][TIT_SLOPE_LIMITS]; /* of the upper and the right slope */
    bool is_plain; /* no leaf has an offset or predicts by the gradient */
    int32_t least_offset; /* that offsets in cells are counted from */
} table;

struct tit_number_plan {
    uint32_t channels;
    palette_kind kind;
    bool copies; /* some code has tokens for them */
    bool used[TIT_CODES_MAX];
    uint32_t log_alphabet;
    uint32_t low_bits; /* of numbers, that stand in tokens */
    tit_lane_slot *slots;
    table palette; /* how its numbers are read, when each group has one */
    table samples;
};

/* Leaves in 32 bits. False when something does not fit. */
static bool pack_cells(tit_number_plan *p, const tit_cells *cells, table *t, uint32_t *to) {
    for (uint32_t i = 0; i < cells->count; ++i) {
        const uint64_t cell = cells->of[i];
        if (i > 0U && cell == cells->of[i - 1U]) {
            to[i] = to[i - 1U];
            continue;
        }
        const int32_t offset = (int32_t)(uint32_t)(cell >> 32U);
        const uint32_t predictor = (uint32_t)cell & ((1U << TIT_CELL_PREDICTOR_BITS) - 1U);
        const uint32_t slots = (uint32_t)cell >> TIT_CELL_PREDICTOR_BITS;
        const int64_t kept = (int64_t)offset - t->least_offset; /* the least is that of the tree, so never negative */
        if (kept >= INT64_C(1) << OFFSET_BITS || slots > (uint32_t)UINT16_MAX) {
            return false;
        }
        const uint32_t side = (predictor == TIT_PREDICT_LEFT || predictor == TIT_PREDICT_GRADIENT) ? 1U : 0U;
        const uint32_t above = (predictor == TIT_PREDICT_UP || predictor == TIT_PREDICT_GRADIENT) ? 1U : 0U;
        to[i] = side << SIDE_BIT | above << ABOVE_BIT | (uint32_t)kept << OFFSET_SHIFT | slots;
        p->used[slots >> p->log_alphabet] = true;
        t->is_plain = t->is_plain && offset == 0 && predictor != TIT_PREDICT_GRADIENT;
    }
    return true;
}

/* Packs the codes that leaves name. False when they do not suit lanes. */
static bool pack_codes(const tit_codes *codes, tit_number_plan *p) {
    bool is_first = true;
    for (uint32_t c = 0; c < codes->count; ++c) {
        if (!p->used[c]) {
            continue;
        }
        p->low_bits = is_first ? codes->configs[c].lsb : p->low_bits;
        is_first = false;
        if (codes->configs[c].lsb != p->low_bits || !tit_lane_pack_code(codes, c, true, p->slots)) {
            return false;
        }
        const tit_lane_slot *slots = p->slots + ((size_t)c << codes->log_alphabet);
        for (uint32_t s = 0; s < 1U << codes->log_alphabet; ++s) {
            p->copies = p->copies || ((slots[s].own | slots[s].other) >> 31U) != 0U;
        }
    }
    return true;
}

static uint32_t larger(uint32_t a, uint32_t b) {
    return (a > b) ? a : b;
}

static bool is_limit_short(const tit_limit_list *list) {
    return list->count == 0U || (list->of[0] >= INT16_MIN && list->of[list->count - 1U] <= INT16_MAX);
}

static int16_t limit_at(const tit_limit_list *list, uint32_t i) {
    return (i < list->count) ? (int16_t)list->of[i] : (int16_t)NO_LIMIT;
}

static bool pack_limits(const tit_cells *cells, table *p) {
    const tit_limit_list *left = &cells->limits[TIT_AXIS_LEFT];
    const tit_limit_list *up = &cells->limits[TIT_AXIS_UP];
    for (uint32_t a = 0; a < TIT_AXIS_ROW; ++a) {
        if (!is_limit_short(&cells->limits[a])) {
            return false;
        }
    }
    if (left->count > MOST_LEFT) {
        return false;
    }
    p->left_count = left->count;
    for (uint32_t i = 0; i < MOST_LEFT; ++i) {
        const uint32_t slope = (uint16_t)limit_at(&cells->limits[TIT_AXIS_LEFT_SLOPE], i);
        for (uint32_t lane = 0; lane < LANES; ++lane) {
            p->left_limits[i][lane] = (int32_t)(slope << 16U | (uint16_t)limit_at(left, i));
        }
    }
    p->left_sizes = (int32_t)(cells->sizes[TIT_AXIS_LEFT_SLOPE] << 16U | cells->sizes[TIT_AXIS_LEFT]);
    p->up_count = up->count;
    for (uint32_t i = 0; i < up->count; ++i) {
        p->up_limits[i] = (int16_t)up->of[i];
    }
    p->up_size = (int16_t)cells->sizes[TIT_AXIS_UP];
    for (uint32_t i = 0; i < TIT_SLOPE_LIMITS; ++i) {
        p->slope_limits[0][i] = limit_at(&cells->limits[TIT_AXIS_UP_SLOPE], i);
        p->slope_limits[1][i] = limit_at(&cells->limits[TIT_AXIS_RIGHT_SLOPE], i);
    }
    return true;
}

/* Tells what left samples count for one by one. False without memory. */
static bool fill_left_levels(tit_guard *guard, const tit_cells *cells, table *t) {
    const tit_limit_list *left = &cells->limits[TIT_AXIS_LEFT];
    const int32_t last = (left->count > 0U) ? left->of[left->count - 1U] : 0;
    t->left_last = (last >= 0) ? (uint32_t)last + 1U : 0U;
    t->left_levels = tit_guard_alloc(guard, t->left_last + 1U, sizeof *t->left_levels);
    if (t->left_levels == NULL || !tit_guard_spend(guard, t->left_last)) {
        return false;
    }
    uint32_t level = 0;
    for (uint32_t v = 0; v <= t->left_last; ++v) {
        while (level < left->count && (int32_t)v > left->of[level]) {
            level += 1U;
        }
        t->left_levels[v] = (uint16_t)(level * cells->sizes[TIT_AXIS_LEFT]);
    }
    return true;
}

/* Lists the streams from which on the tree says something else. False when they are too many. */
static bool find_parts(const tit_read_tree *tree, uint32_t first, uint32_t last, table *t) {
    t->parts[0].stream = first;
    t->part_count = 1U;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property != TIT_STREAM || n->value < (int64_t)first || n->value >= (int64_t)last) {
            continue;
        }
        const uint32_t stream = (uint32_t)n->value + 1U;
        uint32_t at = t->part_count;
        while (t->parts[at - 1U].stream > stream) {
            at -= 1U;
        }
        if (t->parts[at - 1U].stream == stream) {
            continue;
        }
        if (t->part_count == MOST_PARTS) {
            return false;
        }
        memmove(t->parts + at + 1U, t->parts + at, (t->part_count - at) * sizeof *t->parts);
        t->parts[at].stream = stream;
        t->part_count += 1U;
    }
    return true;
}

static uint32_t part_of(const table *t, uint32_t stream) {
    uint32_t part = 0;
    while (part + 1U < t->part_count && t->parts[part + 1U].stream <= stream) {
        part += 1U;
    }
    return part;
}

static bool is_shape_known(const tit_frame_context *c, const tit_read_frame *frame) {
    const uint32_t planes = tit_plane_count(&c->kinds);
    const tit_modular *m = &frame->shared;
    if (!frame->local || frame->coding == NULL || frame->coding->codes.prefix || planes > TIT_LANE_CHANNELS ||
        frame->patches.count > 0U || frame->header.group_dim > WIDEST_GROUP) {
        return false;
    }
    return (m->transform_count == 0U) ? (m->count == planes && frame->here == 0U) : tit_frame_is_indexed(c, frame);
}

/* What kind of palette the first group has. Groups with another one are left to the general way. */
static titellus_status find_kind(const tit_frame_context *c, const tit_read_frame *frame, palette_kind *kind) {
    *kind = PALETTE_OWN;
    if (frame->shared.transform_count == 0U) {
        return TITELLUS_OK;
    }
    tit_group_stream g;
    const titellus_status status = tit_frame_open_group(c, frame, 0U, &g);
    *kind = (status == TITELLUS_OK && g.part.transform_count > 0U) ? PALETTE_PLACES : PALETTE_SHARED;
    tit_modular_close(c->guard, &g.part);
    return tit_guard_status(c->guard);
}

/* What is needed while a table is made. */
typedef struct table_maker {
    tit_guard *guard;
    const tit_coding *coding;
    uint32_t channel;
    tit_number_plan *plan;
    table *table;
    tit_read_tree pruned; /* for one part */
    tit_cells cells;
} table_maker;

/* Finds the limits of all parts, which share them but for those of the rows, and gives the number of cells, or 0. */
static uint32_t measure_parts(table_maker *m) {
    table *t = m->table;
    tit_limit_list *rows = &m->cells.limits[TIT_AXIS_ROW];
    for (uint32_t i = 0; i < t->part_count; ++i) {
        tit_tree_prune(&m->coding->tree, m->channel, t->parts[i].stream, &m->pruned);
        rows->count = 0;
        if (!tit_guard_spend(m->guard, m->pruned.count) || !tit_cells_measure(&m->pruned, &m->cells) ||
            m->cells.selects) {
            return 0;
        }
        t->parts[i].rows = *rows;
    }
    t->row_size = m->cells.sizes[TIT_AXIS_ROW];
    uint32_t cells = 0;
    for (uint32_t i = 0; i < t->part_count; ++i) {
        t->parts[i].first = cells;
        cells += (t->parts[i].rows.count + 1U) * t->row_size;
    }
    return (cells <= MOST_CELLS && pack_limits(&m->cells, t)) ? cells : 0U;
}

static int32_t find_least_offset(const tit_read_tree *tree) {
    int32_t least = INT32_MAX;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        least = (n->property == TIT_READ_LEAF && n->value < least) ? n->value : least;
    }
    return least;
}

static bool fill_parts(table_maker *m) {
    table *t = m->table;
    bool fits = true;
    t->is_plain = true;
    t->least_offset = find_least_offset(&m->coding->tree);
    for (uint32_t i = 0; fits && i < t->part_count; ++i) {
        tit_tree_prune(&m->coding->tree, m->channel, t->parts[i].stream, &m->pruned);
        m->cells.limits[TIT_AXIS_ROW] = t->parts[i].rows;
        fits = tit_cells_size(&m->cells) &&
               tit_cells_fill(m->guard, &m->pruned, m->plan->log_alphabet, &m->cells) == TITELLUS_OK &&
               pack_cells(m->plan, &m->cells, t, t->cells + t->parts[i].first);
        tit_guard_free(m->guard, m->cells.of);
        m->cells.of = NULL;
    }
    return fits;
}

/*
 * Makes the table for one plane of the streams of all groups, from first up to and with last. fits becomes false when
 * lanes cannot read it.
 */
static titellus_status open_table(tit_guard *guard, const tit_coding *coding, uint32_t channel, uint32_t first,
                                  uint32_t last, tit_number_plan *p, table *t, bool *fits) {
    table_maker *m = tit_guard_calloc(guard, 1U, sizeof *m);
    t->parts = tit_guard_calloc(guard, MOST_PARTS, sizeof *t->parts);
    if (m != NULL && t->parts != NULL) {
        *m = (table_maker){.guard = guard, .coding = coding, .channel = channel, .plan = p, .table = t};
        m->pruned.nodes = tit_guard_alloc(guard, coding->tree.count, sizeof *m->pruned.nodes);
    }
    *fits = false;
    if (tit_guard_status(guard) == TITELLUS_OK && find_parts(&coding->tree, first, last, t)) {
        const uint32_t cells = measure_parts(m);
        t->cells = (cells > 0U) ? tit_guard_alloc(guard, cells, sizeof *t->cells) : NULL;
        *fits = t->cells != NULL && fill_left_levels(guard, &m->cells, t) && fill_parts(m);
    }
    if (m != NULL) {
        tit_guard_free(guard, m->pruned.nodes);
    }
    tit_guard_free(guard, m);
    return tit_guard_status(guard);
}

titellus_status tit_number_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_number_plan **plan) {
    *plan = NULL;
    if (!tit_cpu_has_avx2() || !is_shape_known(c, frame)) {
        return TITELLUS_OK;
    }
    const tit_coding *coding = frame->coding;
    const uint32_t first = tit_frame_group_stream(&frame->header, 0U);
    const uint32_t last = first + tit_frame_groups(&frame->header) - 1U;
    tit_number_plan *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    if (p == NULL) {
        return tit_guard_status(c->guard);
    }
    p->channels = tit_plane_count(&c->kinds);
    p->log_alphabet = coding->codes.log_alphabet;
    bool fits = true;
    titellus_status status = find_kind(c, frame, &p->kind);
    if (status == TITELLUS_OK && p->kind == PALETTE_OWN) {
        status = open_table(c->guard, coding, 0U, first, last, p, &p->palette, &fits);
        fits = fits && p->palette.left_count <= 2U;
    }
    if (status == TITELLUS_OK && fits) {
        status =
            open_table(c->guard, coding, (p->kind == PALETTE_SHARED) ? 0U : 1U, first, last, p, &p->samples, &fits);
    }
    if (status == TITELLUS_OK && fits) {
        p->slots = tit_guard_calloc(c->guard, (size_t)coding->codes.count << p->log_alphabet, sizeof *p->slots);
        fits = p->slots != NULL && pack_codes(&coding->codes, p);
    }
    if (!fits || status != TITELLUS_OK) {
        tit_number_plan_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    *plan = p;
    return TITELLUS_OK;
}

void tit_number_plan_close(tit_guard *guard, tit_number_plan *plan) {
    if (plan != NULL) {
        tit_guard_free(guard, plan->slots);
        tit_guard_free(guard, plan->palette.cells);
        tit_guard_free(guard, plan->palette.parts);
        tit_guard_free(guard, plan->palette.left_levels);
        tit_guard_free(guard, plan->samples.cells);
        tit_guard_free(guard, plan->samples.parts);
        tit_guard_free(guard, plan->samples.left_levels);
        tit_guard_free(guard, plan);
    }
}

/* What a lane repeats. */
typedef struct lane_copies {
    uint32_t first; /* how many numbers came before those of this plane */
    uint32_t from;
    uint32_t left;
} lane_copies;

/* The planes that lanes read at a time: their palettes, or their samples. */
typedef struct plane_set {
    uint32_t width; /* of the widest one */
    uint32_t height;
    uint32_t widths[LANES];
    uint32_t heights[LANES];
    size_t row; /* samples from one row to the next, with one column in front and three behind */
    int16_t *samples;
    uint16_t *numbers; /* as the stream gives them, in the order of the samples; or null when nothing is copied */
} plane_set;

typedef struct reader {
    const tit_number_plan *plan;
    const table *table;
    tit_lane_source source;
    tit_lane_state at; /* outside holds the largest sample, without sign */
    uint32_t real; /* a bit for each lane that has a group */
    uint32_t streams[LANES]; /* the number of each group's stream */
    plane_set planes;
    plane_set palettes;
    uint16_t *above; /* for each sample, the part of the number of its cell that the row above decides */
    const tit_codes *codes;
    tit_symbols symbols[LANES]; /* of palettes that were read one by one; their windows hold the numbers */
    uint32_t widest[LANES]; /* side of the planes of a stream, which distances count in */
    lane_copies copies[LANES];
} reader;

/* A row while it is read. */
typedef struct row {
    int16_t *here;
    const int16_t *up;
    __m256i first; /* cell of each lane's part, for rows of this level */
    uint32_t y;
    uint32_t active; /* a bit for each lane whose group reaches this far */
    __m256i left;
    __m256i corner;
    __m256i until; /* for each lane, the column up to which it repeats numbers, which stand in place already */
} row;

TIT_LANE_INLINE __m256i counted(__m256i sizes, __m256i exceeded) {
    return _mm256_sub_epi16(sizes, exceeded);
}

/* Judges all that the row above says. What stands beyond the ends of its lanes has been filled in. */
TIT_AVX2 static void judge_above(const reader *r, const int16_t *up) {
    const table *p = r->table;
    const __m256i sizes[2] = {_mm256_set1_epi16(3), _mm256_set1_epi16(9)};
    __m256i limits[2][TIT_SLOPE_LIMITS];
    for (uint32_t i = 0; i < 2U; ++i) {
        for (uint32_t k = 0; k < TIT_SLOPE_LIMITS; ++k) {
            limits[i][k] = _mm256_set1_epi16(p->slope_limits[i][k]);
        }
    }
    for (uint32_t x = 0; x < r->planes.width * LANES; x += 2U * LANES) {
        const __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(up + x));
        const __m256i before = _mm256_loadu_si256((const __m256i *)(const void *)(up + x - LANES));
        const __m256i behind = _mm256_loadu_si256((const __m256i *)(const void *)(up + x + LANES));
        const __m256i slopes[2] = {_mm256_sub_epi16(before, v), _mm256_sub_epi16(v, behind)};
        __m256i levels = _mm256_setzero_si256();
        for (uint32_t i = 0; i < p->up_count; ++i) {
            levels = counted(levels, _mm256_cmpgt_epi16(v, _mm256_set1_epi16(p->up_limits[i])));
        }
        __m256i sum = _mm256_mullo_epi16(levels, _mm256_set1_epi16(p->up_size));
        for (uint32_t i = 0; i < 2U; ++i) {
            for (uint32_t k = 0; k < TIT_SLOPE_LIMITS; ++k) {
                sum = _mm256_add_epi16(sum, _mm256_and_si256(_mm256_cmpgt_epi16(slopes[i], limits[i][k]), sizes[i]));
            }
        }
        _mm256_storeu_si256((__m256i *)(void *)(r->above + x), sum);
    }
}

TIT_LANE_INLINE __m256i load_above(const reader *r, uint32_t x) {
    return _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(const void *)(r->above + (size_t)x * LANES)));
}

/* In the first row, the left sample stands for those above. */
TIT_LANE_INLINE __m256i judge_top(const table *p, __m256i left) {
    int32_t flat = 0;
    for (uint32_t k = 0; k < TIT_SLOPE_LIMITS; ++k) {
        flat += ((0 > p->slope_limits[0][k]) ? 3 : 0) + ((0 > p->slope_limits[1][k]) ? 9 : 0);
    }
    __m256i levels = _mm256_setzero_si256();
    for (uint32_t i = 0; i < p->up_count; ++i) {
        levels = _mm256_sub_epi32(levels, _mm256_cmpgt_epi32(left, _mm256_set1_epi32(p->up_limits[i])));
    }
    return _mm256_add_epi32(_mm256_mullo_epi32(levels, _mm256_set1_epi32(p->up_size)), _mm256_set1_epi32(flat));
}

/* The leaves of all lanes. Limits are counted in some sums side by side, which have to wait for each other less. */
TIT_LANE_INLINE __m256i find_leaves(const table *p, const row *w, __m256i above, uint32_t sums, uint32_t limits) {
    const __m256i pairs = tit_pair(w->left, _mm256_sub_epi32(w->left, w->corner));
    __m256i levels = _mm256_setzero_si256();
    for (uint32_t i = 0; i < sums; ++i) {
        __m256i sum = _mm256_setzero_si256();
        for (uint32_t k = 0; k < limits; ++k) {
            const __m256i *limit = (const __m256i *)(const void *)p->left_limits[i * limits + k];
            sum = counted(sum, _mm256_cmpgt_epi16(pairs, _mm256_loadu_si256(limit)));
        }
        levels = _mm256_add_epi16(levels, sum);
    }
    const __m256i cells = _mm256_add_epi32(_mm256_madd_epi16(levels, _mm256_set1_epi32(p->left_sizes)), above);
    return tit_look_up(p->cells, _mm256_add_epi32(cells, w->first), sizeof *p->cells);
}

TIT_LANE_INLINE __m256i slots_of(__m256i leaves) {
    return _mm256_and_si256(leaves, _mm256_set1_epi32(UINT16_MAX));
}

/*
 * The leaves of all lanes, and the slots that these lead to. Each lane goes from its left sample to its slot by itself:
 * every sample has to wait for this, and the way through vectors is longer.
 */
TIT_LANE_INLINE __m256i find_slots(const reader *r, const row *w, __m256i above, __m256i states, __m256i slot[4]) {
    const table *t = r->table;
    const uint8_t *cells = (const uint8_t *)t->cells;
    const __m256i slope = _mm256_sub_epi32(w->left, w->corner);
    __m256i rest = _mm256_add_epi32(above, w->first);
    for (uint32_t i = 0; i < TIT_SLOPE_LIMITS; ++i) {
        rest = _mm256_sub_epi32(rest, _mm256_cmpgt_epi32(slope, _mm256_set1_epi32(t->left_limits[i][0] >> 16)));
    }
    uint32_t left[LANES] __attribute__((aligned(32)));
    uint32_t others[LANES] __attribute__((aligned(32)));
    uint32_t numbers[LANES] __attribute__((aligned(32)));
    tit_spread(left, _mm256_min_epu32(w->left, _mm256_set1_epi32((int32_t)t->left_last)));
    tit_spread(others, rest);
    tit_spread(numbers, tit_slot_numbers(&r->source, states));
    const uint8_t *from[LANES];
    int32_t leaves[LANES];
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        const uint8_t *leaf = cells + (size_t)(t->left_levels[left[i]] + others[i]) * sizeof *t->cells;
        uint16_t first; /* the lower half of the leaf */
        memcpy(&first, leaf, sizeof first);
        memcpy(&leaves[i], leaf, sizeof leaves[i]);
        from[i] = (const uint8_t *)(r->source.slots + (first + numbers[i]));
    }
    tit_load_slots(from, slot);
    const __m128i low = _mm_setr_epi32(leaves[0], leaves[1], leaves[2], leaves[3]);
    const __m128i high = _mm_setr_epi32(leaves[4], leaves[5], leaves[6], leaves[7]);
    return _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
}

TIT_LANE_INLINE __m256i choose(__m256i no, __m256i yes, __m256i signs) {
    return _mm256_castps_si256(
        _mm256_blendv_ps(_mm256_castsi256_ps(no), _mm256_castsi256_ps(yes), _mm256_castsi256_ps(signs)));
}

/* What the ways through a row differ in. */
typedef struct way {
    bool is_listed; /* the levels of left samples, or else there are two limits at most */
    bool is_signed;
    bool repeats;
    bool is_plain; /* as in a table */
} way;

/* Turns the numbers of column x into samples. */
TIT_LANE_INLINE void put_samples(const reader *r, row *w, uint32_t x, __m256i up, __m256i leaves, __m256i numbers,
                                 way k, __m256i *outside) {
    const __m256i sign = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_and_si256(numbers, _mm256_set1_epi32(1)));
    const __m256i change = _mm256_xor_si256(_mm256_srli_epi32(numbers, 1), sign);
    __m256i guess = choose(_mm256_setzero_si256(), w->left, leaves);
    __m256i above = up;
    if (!k.is_plain) {
        const __m256i low = _mm256_min_epi32(w->left, up);
        const __m256i high = _mm256_max_epi32(w->left, up);
        const __m256i sloped = _mm256_sub_epi32(_mm256_add_epi32(w->left, up), w->corner);
        above = choose(up, _mm256_max_epi32(_mm256_min_epi32(sloped, high), low), leaves);
    }
    guess = choose(guess, above, _mm256_slli_epi32(leaves, 1));
    if (!k.is_plain) {
        const __m256i kept =
            _mm256_srli_epi32(_mm256_slli_epi32(leaves, 32 - OFFSET_SHIFT - OFFSET_BITS), 32 - OFFSET_BITS);
        guess = _mm256_add_epi32(guess, _mm256_add_epi32(kept, _mm256_set1_epi32(r->table->least_offset)));
    }
    const __m256i sample = _mm256_add_epi32(guess, change);
    *outside = _mm256_max_epu32(*outside, k.is_signed ? _mm256_abs_epi32(sample) : sample);
    tit_store_lanes(w->here + (size_t)x * LANES, sample);
    if (r->planes.numbers != NULL) {
        /* A large number cannot be repeated, though its own sample may be in order. */
        const __m256i is_large = _mm256_cmpeq_epi32(_mm256_max_epu32(numbers, _mm256_set1_epi32(UINT16_MAX)), numbers);
        *outside = _mm256_max_epu32(*outside, _mm256_and_si256(is_large, _mm256_set1_epi32(INT32_MAX)));
        const __m256i packed = _mm256_packus_epi32(numbers, numbers);
        __m128i *to = (__m128i *)(void *)(r->planes.numbers + ((size_t)w->y * r->planes.width + x) * LANES);
        _mm_storeu_si128(to, _mm256_castsi256_si128(_mm256_permute4x64_epi64(packed, 0x08)));
    }
    w->corner = up;
    w->left = sample;
}

static TIT_AVX2 __m256i mask_of(uint32_t lanes) {
    const __m256i bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
    return _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32((int32_t)lanes), bits), bits);
}

/* The numbers of all lanes in a column. */
static inline uint16_t *numbers_at(const plane_set *p, uint32_t y, uint32_t x) {
    return p->numbers + ((size_t)y * p->width + x) * LANES;
}

/* Reads the length and the distance of a copy whose token a lane has taken. */
static void start_copy(reader *r, const row *w, uint32_t x, uint32_t lane, uint32_t token, uint32_t *state,
                       uint32_t *place) {
    lane_copies *c = &r->copies[lane];
    const uint32_t end = r->source.ends[lane] / 8U;
    const uint32_t from = *place / 8U;
    tit_in in = tit_in_open(r->source.data + from, (from < end) ? end - from : 0U);
    tit_in_fill(&in);
    tit_in_drop(&in, *place % 8U);
    tit_symbols symbols = {
        .codes = r->codes,
        .state = *state,
        .given = c->first + w->y * r->planes.widths[lane] + x,
        .width = r->widest[lane],
    };
    tit_symbols_start_copy(&symbols, token, &in);
    c->from = symbols.copy_from;
    c->left = symbols.copy_left;
    *state = symbols.state;
    /* Behind the end, the lane is lost, and its place must not come back. */
    const uint64_t used = (uint64_t)(in.at - r->source.data) * 8U - in.count + in.zeros;
    *place = (tit_in_failed(&in) || from >= end) ? r->source.ends[lane] + 1U : (uint32_t)used;
}

static uint32_t number_at(const plane_set *p, uint32_t lane, uint32_t at) {
    const uint32_t width = p->widths[lane];
    return p->numbers[((size_t)(at / width) * p->width + at % width) * LANES + lane];
}

/* The next number that a lane repeats. */
static uint32_t take_copied(reader *r, uint32_t lane) {
    lane_copies *c = &r->copies[lane];
    const uint32_t at = c->from++;
    c->left -= 1U;
    if (at == UINT32_MAX) { /* in front of the first one */
        return 0U;
    }
    return (at < c->first) ? number_at(&r->palettes, lane, at) : number_at(&r->planes, lane, at - c->first);
}

/*
 * Puts what a lane repeats from column x on to where it belongs, up to the end of the row at most, and gives the column
 * behind. One by one, since a copy may reach into itself.
 */
static uint32_t repeat_numbers(reader *r, const row *w, uint32_t x, uint32_t lane) {
    lane_copies *c = &r->copies[lane];
    const uint32_t width = r->planes.widths[lane];
    const uint32_t end = (c->left < width - x) ? x + c->left : width;
    uint16_t *to = numbers_at(&r->planes, w->y, 0U) + lane;
    while (x < end && (c->from == UINT32_MAX || c->from < c->first)) {
        to[(size_t)x++ * LANES] = (uint16_t)take_copied(r, lane);
    }
    while (x < end) {
        const uint32_t at = c->from - c->first;
        const uint32_t some = (width - at % width < end - x) ? width - at % width : end - x;
        const uint16_t *from = numbers_at(&r->planes, at / width, at % width) + lane;
        for (uint32_t i = 0; i < some; ++i) {
            to[(size_t)(x + i) * LANES] = from[(size_t)i * LANES];
        }
        x += some;
        c->from += some;
        c->left -= some;
    }
    return end;
}

/* Starts the copies of some lanes, whose tokens were taken as numbers. */
TIT_AVX2 static __attribute__((noinline)) void start_copies(reader *r, row *w, uint32_t x, uint32_t starting,
                                                            __m256i numbers, tit_lane_state *at) {
    uint32_t values[LANES];
    uint32_t states[LANES];
    uint32_t places[LANES];
    uint32_t until[LANES];
    memcpy(values, &numbers, sizeof values);
    memcpy(states, &at->states, sizeof states);
    memcpy(places, &at->places, sizeof places);
    memcpy(until, &w->until, sizeof until);
    for (; starting != 0U; starting &= starting - 1U) {
        const uint32_t lane = (uint32_t)__builtin_ctz(starting);
        start_copy(r, w, x, lane, values[lane] & (TIT_LANE_COPY - 1U), &states[lane], &places[lane]);
        until[lane] = repeat_numbers(r, w, x, lane);
    }
    memcpy(&at->states, states, sizeof states);
    memcpy(&at->places, places, sizeof places);
    memcpy(&w->until, until, sizeof until);
}

/* Some columns of a row of one reader. */
typedef struct stretch {
    reader *r;
    row *w;
    uint32_t x;
} stretch;

/*
 * Reads so many columns of one or two stretches side by side. A second reader fills some of the time in which the first
 * one waits for its tables.
 */
TIT_LANE_INLINE void read_on(const stretch *all, uint32_t count, uint32_t columns, way k) {
    const reader here[HALVES] = {*all[0].r, *all[count - 1U].r}; /* copies that nothing else points to */
    row w[HALVES] = {*all[0].w, *all[count - 1U].w};
    tit_lane_state at[HALVES] = {here[0].at, here[1].at};
    __m256i may_start[HALVES];
#pragma GCC unroll 2
    for (uint32_t h = 0; h < count; ++h) {
        may_start[h] = _mm256_and_si256(mask_of(w[h].active), _mm256_set1_epi32(TIT_LANE_COPY));
    }
    for (uint32_t i = 0; i < columns; ++i) {
        __m256i leaves[HALVES];
        __m256i slots[HALVES][4];
#pragma GCC unroll 2
        for (uint32_t h = 0; h < count; ++h) {
            const __m256i above = load_above(&here[h], all[h].x + i);
            if (k.is_listed) {
                leaves[h] = find_slots(&here[h], &w[h], above, at[h].states, slots[h]);
            } else {
                leaves[h] = find_leaves(here[h].table, &w[h], above, 1U, 2U);
            }
        }
#pragma GCC unroll 2
        for (uint32_t h = 0; h < count; ++h) {
            const tit_number_plan *plan = here[h].plan;
            const uint32_t x = all[h].x + i;
            tit_lane_state next = at[h];
            __m256i numbers = k.is_listed
                                  ? tit_take_numbers(&here[h].source, &next, slots[h], plan->low_bits)
                                  : tit_next_numbers(&here[h].source, &next, slots_of(leaves[h]), plan->low_bits);
            if (k.repeats) {
                const __m256i column = _mm256_set1_epi32((int32_t)x);
                const __m256i old = _mm256_cmpgt_epi32(w[h].until, column);
                const __m256i starts = _mm256_andnot_si256(old, _mm256_and_si256(numbers, may_start[h]));
                tit_keep_lanes(&next, &at[h], old);
                if (__builtin_expect(_mm256_testz_si256(starts, starts) == 0, 0)) {
                    const __m256i signs = _mm256_cmpeq_epi32(starts, _mm256_set1_epi32(TIT_LANE_COPY));
                    const uint32_t lanes = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(signs));
                    row changed = w[h]; /* so that the others stay in registers */
                    tit_lane_state state = next;
                    start_copies(all[h].r, &changed, x, lanes, numbers, &state);
                    w[h].until = changed.until;
                    next = state;
                }
                const uint16_t *there = numbers_at(&here[h].planes, w[h].y, x);
                numbers = _mm256_blendv_epi8(
                    numbers, _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(const void *)there)),
                    _mm256_cmpgt_epi32(w[h].until, column));
            }
            at[h] = next;
            put_samples(&here[h], &w[h], x, tit_load_lanes(w[h].up + (size_t)x * LANES), leaves[h], numbers, k,
                        &at[h].outside);
        }
    }
#pragma GCC unroll 2
    for (uint32_t h = 0; h < count; ++h) {
        all[h].r->at = at[h];
        *all[h].w = w[h];
    }
}

typedef void (*reading)(const stretch *all, uint32_t columns);

/* For one reader and for two. */
typedef struct readings {
    reading of[HALVES];
} readings;

#define TIT_READING(name, ...)                                                                                         \
    TIT_AVX2 static void name##_one(const stretch *all, uint32_t columns) {                                            \
        read_on(all, 1U, columns, (way){__VA_ARGS__});                                                                 \
    }                                                                                                                  \
    TIT_AVX2 static void name##_two(const stretch *all, uint32_t columns) {                                            \
        read_on(all, 2U, columns, (way){__VA_ARGS__});                                                                 \
    }

TIT_READING(read_palette, .is_signed = true)
TIT_READING(read_few, .is_listed = false)
TIT_READING(read_plain, .is_listed = true, .is_plain = true)
TIT_READING(read_many, .is_listed = true)
TIT_READING(repeat_palette, .is_signed = true, .repeats = true)
TIT_READING(repeat_few, .repeats = true)
TIT_READING(repeat_plain, .is_listed = true, .is_plain = true, .repeats = true)
TIT_READING(repeat_many, .is_listed = true, .repeats = true)

static readings find_readings(const tit_number_plan *plan, const table *t) {
    static const readings palette[2] = {{{read_palette_one, read_palette_two}},
                                        {{repeat_palette_one, repeat_palette_two}}};
    static const readings few[2] = {{{read_few_one, read_few_two}}, {{repeat_few_one, repeat_few_two}}};
    static const readings plain[2] = {{{read_plain_one, read_plain_two}}, {{repeat_plain_one, repeat_plain_two}}};
    static const readings many[2] = {{{read_many_one, read_many_two}}, {{repeat_many_one, repeat_many_two}}};
    const uint32_t copies = plan->copies ? 1U : 0U;
    if (t == &plan->palette) {
        return palette[copies];
    }
    return (t->left_count <= 2U) ? few[copies] : t->is_plain ? plain[copies] : many[copies];
}

static uint32_t copying_lanes(const reader *r, uint32_t active) {
    uint32_t lanes = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        lanes |= (r->copies[i].left > 0U) ? 1U << i : 0U;
    }
    return lanes & active;
}

/* Reads a column of the first row. */
TIT_AVX2 static __attribute__((noinline)) void read_carefully(reader *r, row *w, uint32_t x) {
    const table *t = r->table;
    const bool is_top = w->y == 0U;
    w->corner = is_top ? w->left : w->corner;
    const __m256i up = is_top ? w->left : tit_load_lanes(w->up + (size_t)x * LANES);
    const __m256i above = is_top ? judge_top(t, w->left) : load_above(r, x);
    const __m256i leaves = find_leaves(t, w, above, 3U, 5U);
    const tit_lane_state old = r->at;
    uint32_t copying = copying_lanes(r, w->active);
    __m256i numbers = tit_next_numbers(&r->source, &r->at, slots_of(leaves), r->plan->low_bits);
    tit_keep_lanes(&r->at, &old, mask_of(copying));
    const __m256i tokens = _mm256_slli_epi32(numbers, 16);
    const uint32_t starting = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(tokens)) & w->active & ~copying;
    copying |= starting;
    if (copying != 0U) {
        uint32_t values[LANES];
        uint32_t states[LANES];
        uint32_t places[LANES];
        memcpy(values, &numbers, sizeof values);
        memcpy(states, &r->at.states, sizeof states);
        memcpy(places, &r->at.places, sizeof places);
        for (uint32_t lanes = copying; lanes != 0U; lanes &= lanes - 1U) {
            const uint32_t lane = (uint32_t)__builtin_ctz(lanes);
            if ((starting >> lane & 1U) != 0U) {
                start_copy(r, w, x, lane, values[lane] & (TIT_LANE_COPY - 1U), &states[lane], &places[lane]);
            }
            values[lane] = (r->copies[lane].left > 0U) ? take_copied(r, lane) : 0U;
        }
        memcpy(&numbers, values, sizeof values);
        memcpy(&r->at.states, states, sizeof states);
        memcpy(&r->at.places, places, sizeof places);
    }
    put_samples(r, w, x, up, leaves, numbers, (way){.is_signed = t == &r->plan->palette}, &r->at.outside);
}

/* The columns at which lanes end, in order. */
typedef struct edges {
    uint32_t of[LANES];
    uint32_t count;
} edges;

static edges find_edges(const reader *r) {
    edges e = {{0}, 0};
    for (uint32_t last = 0;;) {
        uint32_t next = UINT32_MAX;
        for (uint32_t i = 0; i < LANES; ++i) {
            next = ((r->real >> i & 1U) != 0U && r->planes.widths[i] > last && r->planes.widths[i] < next)
                       ? r->planes.widths[i]
                       : next;
        }
        if (next == UINT32_MAX) {
            return e;
        }
        e.of[e.count++] = last = next;
    }
}

/* Fills in what stands around a finished row: at its ends, samples repeat. */
static void close_row(const reader *r, int16_t *samples) {
    memcpy(samples - LANES, samples, LANES * sizeof *samples);
    for (uint32_t i = 0; i < LANES; ++i) {
        if ((r->real >> i & 1U) != 0U) {
            samples[(size_t)r->planes.widths[i] * LANES + i] = samples[(size_t)(r->planes.widths[i] - 1U) * LANES + i];
        }
    }
}

/* The first cell that each lane needs for a row. levels are those that the row before had. */
TIT_AVX2 static __m256i find_first_cells(const reader *r, const uint32_t parts[LANES], uint32_t y,
                                         uint32_t levels[LANES]) {
    uint32_t first[LANES];
    for (uint32_t i = 0; i < LANES; ++i) {
        const table_part *p = &r->table->parts[parts[i]];
        while (levels[i] < p->rows.count && (int64_t)y > p->rows.of[levels[i]]) {
            levels[i] += 1U;
        }
        first[i] = p->first + levels[i] * r->table->row_size;
    }
    __m256i cells;
    memcpy(&cells, first, sizeof cells);
    return cells;
}

/* The way of a reader through its planes, which goes from one stretch to the next. */
typedef struct walk {
    reader *r;
    edges ends;
    uint32_t parts[LANES];
    uint32_t levels[LANES];
    row w;
    uint32_t edge; /* the one that comes next */
    uint32_t x;
    tit_lane_state before; /* when the edge behind was passed */
    bool is_done;
} walk;

TIT_AVX2 static void start_edge(walk *k) {
    const reader *r = k->r;
    k->w.active = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        const bool is_there = (r->real >> i & 1U) != 0U && k->x < r->planes.widths[i] && k->w.y < r->planes.heights[i];
        k->w.active |= is_there ? 1U << i : 0U;
    }
    k->before = r->at;
}

TIT_AVX2 static void start_row(walk *k, uint32_t y) {
    reader *r = k->r;
    row w = {.here = r->planes.samples + y * r->planes.row, .y = y};
    w.first = find_first_cells(r, k->parts, y, k->levels);
    w.left = w.corner = w.until = _mm256_setzero_si256();
    if (y > 0U) {
        uint32_t until[LANES] = {0};
        for (uint32_t i = 0; i < LANES; ++i) {
            const bool repeats = (r->real >> i & 1U) != 0U && r->copies[i].left > 0U && y < r->planes.heights[i];
            until[i] = repeats ? repeat_numbers(r, &w, 0U, i) : 0U;
        }
        memcpy(&w.until, until, sizeof until);
        w.up = w.here - r->planes.row;
        w.left = w.corner = tit_load_lanes(w.up);
        judge_above(r, w.up);
    }
    k->w = w;
    k->edge = 0;
    k->x = 0;
    start_edge(k);
}

/* Ends a part of a row between two edges, and what ends with it. */
TIT_AVX2 static void end_edge(walk *k) {
    reader *r = k->r;
    k->x = k->ends.of[k->edge];
    /* The others have read on without sense. */
    tit_keep_lanes(&r->at, &k->before, mask_of(~k->w.active));
    k->edge += 1U;
    if (k->edge < k->ends.count) {
        start_edge(k);
        return;
    }
    close_row(r, k->w.here);
    if (k->w.y + 1U < r->planes.height) {
        start_row(k, k->w.y + 1U);
    } else {
        k->is_done = true;
    }
}

/* Goes on to the next stretch, which lasts until the next edge, or to the end. */
TIT_AVX2 static void find_stretch(walk *k) {
    while (!k->is_done && (k->w.active == 0U || k->w.y == 0U || k->x == k->ends.of[k->edge])) {
        for (; k->w.active != 0U && k->x < k->ends.of[k->edge]; ++k->x) {
            read_carefully(k->r, &k->w, k->x);
        }
        end_edge(k);
    }
}

TIT_AVX2 static void start_walk(walk *k, reader *r) {
    k->r = r;
    k->ends = find_edges(r);
    k->is_done = r->planes.height == 0U || k->ends.count == 0U;
    for (uint32_t i = 0; i < LANES; ++i) {
        k->parts[i] = ((r->real >> i & 1U) != 0U) ? part_of(r->table, r->streams[i]) : 0U;
    }
    if (!k->is_done) {
        start_row(k, 0U);
        find_stretch(k);
    }
}

static uint32_t columns_left(const walk *k) {
    return k->ends.of[k->edge] - k->x;
}

/* Reads the planes that one or two readers have set up. */
TIT_AVX2 static titellus_status read_planes(tit_guard *guard, reader *readers, uint32_t count) {
    walk walks[HALVES];
    memset(walks, 0, sizeof walks);
    for (uint32_t h = 0; h < count; ++h) {
        const plane_set *p = &readers[h].planes;
        if (!tit_guard_spend(guard, (uint64_t)p->width * p->height * LANES)) {
            return tit_guard_status(guard);
        }
        start_walk(&walks[h], &readers[h]);
    }
    const readings with = find_readings(readers[0].plan, readers[0].table);
    walk *a = &walks[0];
    walk *b = &walks[count - 1U];
    while (count == HALVES && !a->is_done && !b->is_done) {
        const stretch both[HALVES] = {{.r = a->r, .w = &a->w, .x = a->x}, {.r = b->r, .w = &b->w, .x = b->x}};
        const uint32_t columns = (columns_left(a) < columns_left(b)) ? columns_left(a) : columns_left(b);
        with.of[1](both, columns);
        a->x += columns;
        b->x += columns;
        find_stretch(a);
        find_stretch(b);
    }
    for (walk *k = a; k <= b; ++k) {
        while (!k->is_done) {
            const stretch one = {.r = k->r, .w = &k->w, .x = k->x};
            with.of[0](&one, columns_left(k));
            k->x = k->ends.of[k->edge];
            find_stretch(k);
        }
    }
    return TITELLUS_OK;
}

static bool are_places_inside(const tit_plane *places, uint32_t count) {
    uint32_t largest = 0;
    for (uint32_t i = 0; i < places->width; ++i) {
        largest = larger(largest, (uint32_t)places->data[i]);
    }
    return largest < count;
}

/* Reads the front of a group. What is wrong with it is left to the general way to find. */
static bool open_lane(const tit_frame_context *c, const tit_read_frame *frame, uint32_t lane, uint32_t group, reader *r,
                      int32_t **places, tit_lane_stream *s) {
    const tit_number_plan *plan = r->plan;
    tit_group_stream g;
    const tit_area a = tit_area_of_group(&frame->header, group);
    const titellus_status status = tit_frame_open_group(c, frame, group, &g);
    const tit_modular *part = &g.part;
    bool fits = status == TITELLUS_OK && part->shares_coding;
    const uint32_t rows = (plan->kind == PALETTE_OWN) ? plan->channels : (plan->kind == PALETTE_PLACES) ? 1U : 0U;
    if (fits && rows > 0U) {
        const tit_transform *t = part->transforms;
        fits = part->transform_count == 1U && t->kind == TIT_TRANSFORM_PALETTE && t->first == 0U && t->deltas == 0U &&
               t->planes == rows && part->count == 2U && part->meta == 1U && part->planes[0].width > 0U &&
               part->planes[0].width <= MOST_COLOURS;
    } else if (fits) {
        fits = part->transform_count == 0U && part->count == 1U;
    }
    r->palettes.widths[lane] = (fits && rows > 0U) ? part->planes[0].width : 0U;
    r->widest[lane] = larger(r->palettes.widths[lane], a.width);
    uint32_t state = 0;
    if (fits && plan->kind == PALETTE_PLACES) {
        const tit_plane *shared = &frame->shared.planes[0];
        fits = tit_modular_read_first(c->guard, &g.in, &g.part, 1U, g.number, frame->coding, &r->symbols[lane]) ==
                   TITELLUS_OK &&
               are_places_inside(&g.part.planes[0], shared->width) &&
               r->symbols[lane].copy_left == 0U; /* else a copy goes on from the palette into the pixels */
        state = r->symbols[lane].state;
        *places = g.part.planes[0].data;
        g.part.planes[0].borrowed = true;
    } else if (fits) {
        state = tit_in_read(&g.in, 32U);
    }
    tit_modular_close(c->guard, &g.part);
    if (!fits) {
        return false;
    }
    r->streams[lane] = tit_frame_group_stream(&frame->header, group);
    r->palettes.heights[lane] = rows;
    r->palettes.width = larger(r->palettes.width, r->palettes.widths[lane]);
    r->palettes.height = rows;
    r->planes.widths[lane] = a.width;
    r->planes.heights[lane] = a.height;
    r->planes.width = larger(r->planes.width, a.width);
    r->planes.height = larger(r->planes.height, a.height);
    r->real |= 1U << lane;
    return tit_lane_stream_from(&g.in, state, g.start, g.size, s);
}

/* Room for the planes that are listed. The samples are the start of what is to be freed, but for LANES of them. */
static bool reserve_planes(tit_guard *guard, const tit_number_plan *plan, plane_set *p) {
    p->row = (size_t)(p->width + 4U) * LANES;
    const size_t samples = p->row * p->height;
    int16_t *memory = tit_guard_alloc_briefly(
        guard, samples + (plan->copies ? (size_t)p->width * p->height * LANES : 0U), sizeof *memory);
    if (memory == NULL) {
        return false;
    }
    p->samples = memory + LANES;
    p->numbers = plan->copies ? (uint16_t *)memory + samples : NULL;
    return true;
}

static void free_planes(tit_guard *guard, plane_set *p) {
    tit_guard_free(guard, (p->samples != NULL) ? p->samples - LANES : NULL);
    p->samples = NULL;
}

/* Forgets lanes whose palettes hold a value of either sign that is so large that slopes might not fit 16 bits. */
static void drop_lanes(reader *r) {
    uint32_t outside[LANES];
    memcpy(outside, &r->at.outside, sizeof outside);
    for (uint32_t i = 0; i < LANES; ++i) {
        r->real &= ~((outside[i] > INT16_MAX / 2) ? 1U << i : 0U);
    }
    memset(&r->at.outside, 0, sizeof r->at.outside);
}

/* Reads the palettes, whose numbers may be repeated later on. */
static titellus_status read_palettes(tit_guard *guard, reader *r) {
    const plane_set samples = r->planes;
    if (!reserve_planes(guard, r->plan, &r->palettes)) {
        return tit_guard_status(guard);
    }
    r->table = &r->plan->palette;
    r->planes = r->palettes;
    const titellus_status status = read_planes(guard, r, 1U);
    r->planes = samples;
    drop_lanes(r);
    for (uint32_t i = 0; i < LANES; ++i) {
        r->copies[i].first = r->palettes.widths[i] * r->palettes.heights[i];
    }
    return status;
}

/* Lays the numbers of palettes that were read one by one down where copies find them. */
static titellus_status lay_down_palettes(tit_guard *guard, reader *r) {
    if (!r->plan->copies) {
        return TITELLUS_OK;
    }
    if (!reserve_planes(guard, r->plan, &r->palettes)) {
        return tit_guard_status(guard);
    }
    for (uint32_t lane = 0; lane < LANES; ++lane) {
        const uint32_t count = ((r->real >> lane & 1U) != 0U) ? r->palettes.widths[lane] : 0U;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t number = r->symbols[lane].window[i];
            /* The largest one stands for all beyond it, and a sample that repeats it is no good: see put_samples. */
            r->palettes.numbers[(size_t)i * LANES + lane] = (uint16_t)((number > UINT16_MAX) ? UINT16_MAX : number);
        }
        r->copies[lane].first = count;
    }
    return TITELLUS_OK;
}

/* Tells the lanes that came to a sound end. */
static void check_lanes(const reader *r, tit_lane_batch *b, uint32_t first) {
    uint32_t places[LANES];
    uint32_t outside[LANES];
    uint32_t states[LANES];
    memcpy(places, &r->at.places, sizeof places);
    memcpy(outside, &r->at.outside, sizeof outside);
    memcpy(states, &r->at.states, sizeof states);
    for (uint32_t i = 0; i < LANES && first + i < b->count; ++i) {
        b->done[first + i] = (r->real >> i & 1U) != 0U && places[i] <= r->source.ends[i] &&
                             states[i] == TIT_ANS_INITIAL && outside[i] < b->colours[first + i].count &&
                             outside[i] <= INT16_MAX;
    }
}

/* Reads the palettes of a reader and makes room for its samples. */
static titellus_status start_samples(tit_guard *guard, reader *r) {
    const uint32_t widest = larger(r->palettes.width, r->planes.width);
    r->above = tit_guard_alloc(guard, (size_t)(widest + 4U) * LANES, sizeof *r->above);
    titellus_status status = (r->above == NULL) ? tit_guard_status(guard) : TITELLUS_OK;
    if (status == TITELLUS_OK && r->plan->kind == PALETTE_OWN) {
        status = read_palettes(guard, r);
    } else if (status == TITELLUS_OK && r->plan->kind == PALETTE_PLACES) {
        status = lay_down_palettes(guard, r);
    }
    if (status == TITELLUS_OK && !reserve_planes(guard, r->plan, &r->planes)) {
        status = tit_guard_status(guard);
    }
    r->table = &r->plan->samples;
    return status;
}

/* Tells where the colours of the groups of a reader are, and how many a group has at most. */
static uint32_t find_colours(const tit_read_frame *frame, const reader *r, tit_lane_batch *b, uint32_t first) {
    const tit_plane *shared = &frame->shared.planes[0];
    uint32_t most = 0;
    for (uint32_t i = 0; i < LANES && first + i < b->count; ++i) {
        tit_lane_colours *of = &b->colours[first + i];
        if (r->plan->kind == PALETTE_OWN) {
            *of = (tit_lane_colours){.own = r->palettes.samples + i, .count = r->palettes.widths[i]};
            of->stride = r->palettes.row;
        } else {
            of->shared = shared->data;
            of->stride = shared->stride;
            of->shared_count = shared->width;
            of->count = (r->plan->kind == PALETTE_PLACES) ? r->palettes.widths[i] : shared->width;
        }
        most = larger(most, of->count);
    }
    return most;
}

/* Opens the groups from the first one on. A reader without any of them has no real lane. */
static titellus_status open_reader(const tit_frame_context *c, const tit_read_frame *frame, tit_lane_batch *b,
                                   uint32_t first, reader *r) {
    tit_lane_stream streams[LANES] = {{0}};
    for (uint32_t i = 0; i < LANES && first + i < b->count; ++i) {
        const uint32_t at = first + i;
        if (!open_lane(c, frame, i, b->groups[at], r, &b->colours[at].places, &streams[i])) {
            r->real &= ~(1U << i);
        }
    }
    const titellus_status status = tit_guard_status(c->guard);
    if (r->real == 0U || status != TITELLUS_OK) {
        return status;
    }
    if (!tit_lane_streams_join(c->guard, streams, &r->source, &r->at)) {
        r->real = 0U; /* also when they are too long for the lanes, which is no failure */
        return tit_guard_status(c->guard);
    }
    return start_samples(c->guard, r);
}

static void close_reader(tit_guard *guard, reader *r) {
    for (uint32_t i = 0; i < LANES; ++i) {
        tit_symbols_close(guard, &r->symbols[i]);
    }
    free_planes(guard, &r->planes);
    free_planes(guard, &r->palettes);
    tit_guard_free(guard, r->above);
    tit_guard_free(guard, r->source.data);
    memset(r, 0, sizeof *r);
}

titellus_status tit_numbers_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_number_plan *plan,
                                 tit_lane_batch *b) {
    reader all[HALVES];
    memset(all, 0, sizeof all);
    const uint32_t opened = tit_divide_up(b->count, LANES);
    uint32_t count = 0; /* of readers that have something to read; these stand first */
    uint32_t most = 0;
    titellus_status status = TITELLUS_OK;
    uint32_t firsts[HALVES] = {0};
    for (uint32_t h = 0; h < opened && status == TITELLUS_OK; ++h) {
        reader *r = &all[count];
        r->plan = plan;
        r->codes = &frame->coding->codes;
        r->source.slots = plan->slots;
        r->source.log_alphabet = plan->log_alphabet;
        status = open_reader(c, frame, b, h * LANES, r);
        if (r->real != 0U || status != TITELLUS_OK) {
            firsts[count++] = h * LANES;
        } else {
            close_reader(c->guard, r);
        }
    }
    if (count > 0U && status == TITELLUS_OK) {
        status = read_planes(c->guard, all, count);
    }
    for (uint32_t h = 0; h < count; ++h) {
        reader *r = &all[h];
        if (status == TITELLUS_OK) {
            most = larger(most, find_colours(frame, r, b, firsts[h]));
            check_lanes(r, b, firsts[h]);
        }
        /* The batch keeps the samples, and the palettes, until it is closed. */
        b->numbers[firsts[h] / LANES] = (tit_lane_numbers){
            .samples = r->planes.samples,
            .palettes = r->palettes.samples,
            .row = r->planes.row,
        };
        r->planes.samples = NULL;
        r->palettes.samples = NULL;
        close_reader(c->guard, r);
    }
    if (count > 0U && status == TITELLUS_OK) {
        const uint32_t whole = (plan->kind == PALETTE_PLACES) ? frame->shared.planes[0].width : 0U;
        b->tint_count = most;
        b->tints = tit_guard_alloc(c->guard, (size_t)most + whole, sizeof *b->tints);
        status = (b->tints == NULL) ? tit_guard_status(c->guard) : TITELLUS_OK;
    }
    return status;
}

/* A colour as a pixel of a target. Bits that do not fit into a place are added to rest. */
static uint64_t mix_colour(const int32_t v[PLACES], bool is_mixed, uint32_t *rest) {
    uint64_t pixel = 0;
    for (uint32_t k = 0; k < PLACES; ++k) {
        if (is_mixed) {
            *rest |= (uint32_t)(v[k] ^ (int16_t)(uint16_t)((uint32_t)v[k] & UINT16_MAX));
            pixel |= (uint64_t)((uint32_t)v[k] & UINT16_MAX) << (16U * k);
        } else {
            pixel |= (uint64_t)((v[k] < 0)           ? 0U
                                : (v[k] > UINT8_MAX) ? (uint32_t)UINT8_MAX
                                                     : (uint32_t)v[k])
                     << (8U * k);
        }
    }
    return pixel;
}

/* What stands in a place of a pixel for which there is no channel. */
static int32_t filling_of(const tit_lane_target *t) {
    return (t->mixed != NULL) ? 0 : UINT8_MAX;
}

/* The colours that a group brought as pixels of a target. */
static void mix_own_colours(const tit_lane_colours *c, const tit_lane_target *t, uint64_t *tints) {
    static const int16_t none = 0;
    const int16_t *from[PLACES];
    size_t steps[PLACES];
    int32_t filling[PLACES];
    uint32_t rest = 0; /* stays 0, since these have 16 bits */
    for (uint32_t k = 0; k < PLACES; ++k) {
        const bool is_there = t->planes[k] != TIT_NO_ALPHA;
        from[k] = is_there ? c->own + (size_t)t->planes[k] * c->stride : &none;
        steps[k] = is_there ? LANES : 0U;
        filling[k] = is_there ? 0 : filling_of(t);
    }
    for (size_t i = 0; i < c->count; ++i) {
        int32_t v[PLACES];
        for (uint32_t k = 0; k < PLACES; ++k) {
            v[k] = from[k][i * steps[k]] + filling[k];
        }
        tints[i] = mix_colour(v, t->mixed != NULL, &rest);
    }
}

/* The colours of a shared palette as pixels of a target. False when one does not fit into 16 bits. */
TIT_AVX2 static bool mix_shared_colours(const tit_lane_colours *c, const tit_lane_target *t, uint32_t count,
                                        uint64_t *tints) {
    const bool is_mixed = t->mixed != NULL;
    const __m256i low = _mm256_set1_epi32(UINT16_MAX);
    __m256i lost = _mm256_setzero_si256();
    uint32_t i = 0;
    for (; i + LANES <= count; i += LANES) {
        __m256i v[PLACES];
        for (uint32_t k = 0; k < PLACES; ++k) {
            const int32_t *plane =
                c->shared + (size_t)(uint32_t)((t->planes[k] == TIT_NO_ALPHA) ? 0 : t->planes[k]) * c->stride;
            v[k] = (t->planes[k] == TIT_NO_ALPHA) ? _mm256_set1_epi32(filling_of(t))
                                                  : _mm256_loadu_si256((const __m256i *)(const void *)(plane + i));
            if (is_mixed) {
                const __m256i kept = _mm256_srai_epi32(_mm256_slli_epi32(v[k], 16), 16);
                lost = _mm256_or_si256(lost, _mm256_xor_si256(v[k], kept));
            } else {
                v[k] = _mm256_min_epi32(_mm256_max_epi32(v[k], _mm256_setzero_si256()), _mm256_set1_epi32(UINT8_MAX));
            }
        }
        const uint32_t bits = is_mixed ? 16U : 8U;
        const __m256i first = _mm256_or_si256(_mm256_and_si256(v[0], low), _mm256_slli_epi32(v[1], (int)bits));
        const __m256i second = _mm256_or_si256(_mm256_and_si256(v[2], low), _mm256_slli_epi32(v[3], (int)bits));
        const __m256i near = is_mixed ? first : _mm256_or_si256(first, _mm256_slli_epi32(second, 16));
        const __m256i far = is_mixed ? second : _mm256_setzero_si256();
        const __m256i a = _mm256_unpacklo_epi32(near, far);
        const __m256i b = _mm256_unpackhi_epi32(near, far);
        _mm256_storeu_si256((__m256i *)(void *)(tints + i), _mm256_permute2x128_si256(a, b, 0x20));
        _mm256_storeu_si256((__m256i *)(void *)(tints + i + LANES / 2), _mm256_permute2x128_si256(a, b, 0x31));
    }
    uint32_t rest = (_mm256_testz_si256(lost, lost) == 0) ? 1U : 0U;
    for (; i < count; ++i) {
        int32_t v[PLACES];
        for (uint32_t k = 0; k < PLACES; ++k) {
            const int32_t plane = t->planes[k];
            v[k] = (plane == TIT_NO_ALPHA) ? filling_of(t) : c->shared[(size_t)(uint32_t)plane * c->stride + i];
        }
        tints[i] = mix_colour(v, is_mixed, &rest);
    }
    return rest == 0U;
}

/* The way in which the groups of a batch come to their tints. All targets are of one kind. */
typedef struct tint_maker {
    const int32_t *shared; /* the palette whose colours have been mixed, or null */
    bool fits;
} tint_maker;

/* The tints of a group, or null when some colour does not fit into 16 bits. */
static const uint64_t *find_tints(tint_maker *m, const tit_lane_batch *b, const tit_lane_colours *c,
                                  const tit_lane_target *t) {
    if (c->own != NULL) {
        mix_own_colours(c, t, b->tints);
        return b->tints;
    }
    uint64_t *all = b->tints + ((c->places != NULL) ? b->tint_count : 0U);
    if (m->shared != c->shared) {
        m->shared = c->shared;
        m->fits = mix_shared_colours(c, t, c->shared_count, all);
    }
    if (!m->fits || c->places == NULL) {
        return m->fits ? all : NULL;
    }
    for (uint32_t i = 0; i < c->count; ++i) {
        b->tints[i] = all[c->places[i]];
    }
    return b->tints;
}

static inline __attribute__((always_inline)) void put_row(const int16_t *from, uint32_t width, const uint64_t *tints,
                                                          uint32_t bytes, uint8_t *to) {
    for (uint32_t x = 0; x < width; ++x) {
        memcpy(to + (size_t)x * bytes, &tints[(uint16_t)from[(size_t)x * LANES]], bytes);
    }
}

/* Writes a row of a lane that is done, if the row lies on its part. */
static inline __attribute__((always_inline)) void
store_row(const tit_lane_batch *b, uint32_t lane, const tit_lane_target *t, const uint64_t *tints, uint32_t y) {
    const tit_lane_numbers *n = &b->numbers[lane / LANES];
    if (y < t->part.top || y - t->part.top >= t->part.height) {
        return;
    }
    const int16_t *from = n->samples + (size_t)y * n->row + (size_t)t->part.left * LANES + lane % LANES;
    const ptrdiff_t at = (ptrdiff_t)(y - t->part.top);
    if (t->mixed != NULL) {
        put_row(from, t->part.width, tints, 8U, (uint8_t *)(t->mixed + at * t->mixed_stride));
    } else if (t->pixel_bytes == 4U) {
        put_row(from, t->part.width, tints, 4U, t->bytes + at * t->bytes_stride);
    } else {
        put_row(from, t->part.width, tints, 3U, t->bytes + at * t->bytes_stride);
    }
}

void tit_numbers_store(tit_lane_batch *b, const tit_lane_target *targets) {
    tint_maker maker = {.shared = NULL};
    for (uint32_t first = 0; first < b->count; first += LANES) {
        const uint32_t end = (b->count - first < LANES) ? b->count : first + LANES;
        uint32_t together[LANES]; /* lanes with the same tints go row by row, since their numbers lie side by side */
        uint32_t count = 0;
        uint32_t rows = 0; /* behind the last one of these */
        const uint64_t *tints = NULL;
        for (uint32_t lane = first; lane < end; ++lane) {
            const tit_area part = targets[lane].part;
            const tit_lane_colours *c = &b->colours[lane];
            const uint64_t *own = b->done[lane] ? find_tints(&maker, b, c, &targets[lane]) : NULL;
            b->done[lane] = own != NULL;
            if (own != NULL && c->own == NULL && c->places == NULL) {
                tints = own;
                together[count++] = lane;
                rows = larger(rows, part.top + part.height);
                continue;
            }
            for (uint32_t y = part.top; own != NULL && y < part.top + part.height; ++y) {
                store_row(b, lane, &targets[lane], own, y);
            }
        }
        for (uint32_t y = 0; y < rows; ++y) {
            for (uint32_t i = 0; i < count; ++i) {
                store_row(b, together[i], &targets[together[i]], tints, y);
            }
        }
    }
}

#else

titellus_status tit_number_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_number_plan **plan) {
    (void)c;
    (void)frame;
    *plan = NULL;
    return TITELLUS_OK;
}

void tit_number_plan_close(tit_guard *guard, tit_number_plan *plan) {
    (void)guard;
    (void)plan;
}

/* Without a plan, these are not called. */
titellus_status tit_numbers_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_number_plan *plan,
                                 tit_lane_batch *batch) {
    (void)c;
    (void)frame;
    (void)plan;
    memset(batch->done, 0, sizeof batch->done);
    return TITELLUS_OK;
}

void tit_numbers_store(tit_lane_batch *batch, const tit_lane_target *targets) {
    (void)batch;
    (void)targets;
}

#endif
