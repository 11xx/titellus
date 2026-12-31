#include "read_modular.h"

#include "read_by_sets.h"
#include "read_quick.h"
#include "read_transform.h"

enum {
    STRIDE_STEP = 16,
    TREE_HEIGHT_STEP = 32, /* questions that cost about as much work as the rest of a sample */
    CANCEL_ROWS = 64,
    LOCAL_NODES = 1 << 20,
    LOCAL_NODES_LEAST = 1024,
    ROWS_ABOVE = 2, /* that a sample may depend on */
    PASSING_ROWS = 16, /* memory for rows that are handed on */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

void tit_modular_open(tit_modular *m, uint32_t depth) {
    *m = (tit_modular){.depth = depth};
}

static void release_plane(tit_guard *guard, tit_plane *p) {
    if (!p->borrowed) {
        tit_guard_free(guard, p->data);
    }
}

void tit_modular_close(tit_guard *guard, tit_modular *m) {
    for (uint32_t i = 0; i < m->count; ++i) {
        release_plane(guard, &m->planes[i]);
    }
    for (uint32_t i = 0; i < m->transform_count; ++i) {
        tit_transform_close(guard, &m->transforms[i]);
    }
    tit_guard_free(guard, m->planes);
    tit_guard_free(guard, m->transforms);
    *m = (tit_modular){0};
}

titellus_status tit_modular_insert(tit_guard *guard, tit_modular *m, uint32_t at, tit_plane plane) {
    if (m->count >= TIT_MAX_PLANES) {
        return TITELLUS_UNSUPPORTED;
    }
    if (m->count == m->capacity) {
        const uint32_t capacity = m->capacity * 2U + 8U;
        tit_plane *planes = tit_guard_grow(guard, m->planes, capacity, sizeof *planes);
        if (planes == NULL) {
            return tit_guard_status(guard);
        }
        m->planes = planes;
        m->capacity = capacity;
    }
    memmove(m->planes + at + 1U, m->planes + at, (m->count - at) * sizeof *m->planes);
    m->planes[at] = plane;
    m->count += 1U;
    return TITELLUS_OK;
}

void tit_modular_remove(tit_guard *guard, tit_modular *m, uint32_t at, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        release_plane(guard, &m->planes[at + i]);
    }
    memmove(m->planes + at, m->planes + at + count, (m->count - at - count) * sizeof *m->planes);
    m->count -= count;
}

titellus_status tit_plane_reserve(tit_guard *guard, tit_plane *plane, bool zero) {
    if (plane->data != NULL || tit_plane_is_empty(plane)) {
        return TITELLUS_OK;
    }
    const size_t stride = ((size_t)plane->width + STRIDE_STEP - 1U) / STRIDE_STEP * STRIDE_STEP;
    if (!tit_guard_spend(guard, (uint64_t)plane->width * plane->height)) {
        return tit_guard_status(guard);
    }
    plane->data = zero ? tit_guard_calloc(guard, stride * plane->height, sizeof *plane->data)
                       : tit_guard_alloc(guard, stride * plane->height, sizeof *plane->data);
    if (plane->data == NULL) {
        return tit_guard_status(guard);
    }
    plane->stride = stride;
    plane->borrowed = false;
    return TITELLUS_OK;
}

titellus_status tit_modular_read_front(tit_guard *guard, tit_in *in, tit_modular *m) {
    static const tit_u32 count_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 8U}};
    m->shares_coding = tit_in_flag(in);
    tit_weights_read(in, &m->weights);
    const uint32_t count = tit_in_read_u32(in, &count_field);
    if (count > 0U) {
        m->transforms = tit_guard_calloc(guard, count, sizeof *m->transforms);
        if (m->transforms == NULL) {
            return tit_guard_status(guard);
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        m->transform_count = i + 1U;
        const titellus_status status = tit_transform_read(guard, in, m, &m->transforms[i]);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (tit_in_failed(in)) {
            return TITELLUS_DAMAGED;
        }
    }
    return tit_in_failed(in) ? TITELLUS_DAMAGED : TITELLUS_OK;
}

uint32_t tit_modular_here(const tit_modular *m, uint32_t longest) {
    uint32_t i = m->meta;
    while (i < m->count && m->planes[i].width <= longest && m->planes[i].height <= longest) {
        i += 1U;
    }
    return i;
}

tit_near tit_near_at(const tit_plane *plane, const int32_t *row, uint32_t x, uint32_t y) {
    const int32_t *up = (y > 0U) ? row - plane->stride : row;
    tit_near n;
    n.left = (x > 0U) ? row[x - 1U] : (y > 0U) ? up[0] : 0;
    n.up = (y > 0U) ? up[x] : n.left;
    n.up_left = (x > 0U && y > 0U) ? up[x - 1U] : n.left;
    n.up_right = (x + 1U < plane->width && y > 0U) ? up[x + 1U] : n.up;
    n.up_right_right = (x + 2U < plane->width && y > 0U) ? up[x + 2U] : n.up_right;
    n.up_up = (y > 1U) ? up[(ptrdiff_t)x - (ptrdiff_t)plane->stride] : n.up;
    n.left_left = (x > 1U) ? row[x - 2U] : n.left;
    return n;
}

/* The same away from the edges: two samples from the left and right ones, and two rows from the top. */
static ALWAYS_INLINE tit_near near_inside(const int32_t *at, size_t stride) {
    const int32_t *up = at - stride;
    return (tit_near){
        .left = at[-1],
        .up = up[0],
        .up_left = up[-1],
        .up_right = up[1],
        .up_up = *(up - stride),
        .left_left = at[-2],
        .up_right_right = up[2],
    };
}

static ALWAYS_INLINE int64_t clamped_gradient(int64_t left, int64_t up, int64_t up_left) {
    const int64_t low = (left < up) ? left : up;
    const int64_t high = (left < up) ? up : left;
    const int64_t gradient = left + up - up_left;
    return (up_left >= high) ? low : (up_left <= low) ? high : gradient;
}

static int64_t size_of(int64_t v) {
    return (v < 0) ? -v : v;
}

static ALWAYS_INLINE int64_t predict(tit_predictor predictor, const tit_near *n) {
    switch (predictor) {
    case TIT_PREDICT_ZERO:
    case TIT_PREDICT_WEIGHTED:
        return 0;
    case TIT_PREDICT_LEFT:
        return n->left;
    case TIT_PREDICT_UP:
        return n->up;
    case TIT_PREDICT_MEAN:
        return (n->left + n->up) / 2;
    case TIT_PREDICT_SELECT:
        return (size_of(n->up - n->up_left) < size_of(n->left - n->up_left)) ? n->left : n->up;
    case TIT_PREDICT_GRADIENT:
        return clamped_gradient(n->left, n->up, n->up_left);
    case TIT_PREDICT_UPPER_RIGHT:
        return n->up_right;
    case TIT_PREDICT_UPPER_LEFT:
        return n->up_left;
    case TIT_PREDICT_LEFT_LEFT:
        return n->left_left;
    case TIT_PREDICT_MEAN_LEFT_UPPER_LEFT:
        return (n->left + n->up_left) / 2;
    case TIT_PREDICT_MEAN_UPPER_LEFT_UP:
        return (n->up_left + n->up) / 2;
    case TIT_PREDICT_MEAN_UP_UPPER_RIGHT:
        return (n->up + n->up_right) / 2;
    case TIT_PREDICT_WIDE:
        return (6 * n->up - 2 * n->up_up + 7 * n->left + n->left_left + n->up_right_right + 3 * n->up_right + 8) / 16;
    }
    return 0;
}

int64_t tit_predict(tit_predictor predictor, const tit_near *near) {
    return predict(predictor, near);
}

/* What reading a plane needs beside the plane itself. */
typedef struct plane_reader {
    tit_in *in;
    tit_symbols *symbols;
    const tit_read_tree *tree;
    const tit_plane *plane;
    tit_weighted weighted;
    int32_t *before; /* the properties of earlier channels, for each sample of the row */
    uint32_t before_count; /* of them, for one sample */
    tit_predictor predictor; /* of all leaves, when they are alike */
    const tit_row_sink *sink; /* or null when the plane keeps its rows */
    tit_set_reader *by_sets; /* or null */
    int32_t properties[TIT_PROPERTIES];
} plane_reader;

static ALWAYS_INLINE int32_t shorten(int64_t v) {
    return (int32_t)(uint32_t)(uint64_t)v;
}

static ALWAYS_INLINE void set_properties(int32_t *p, uint32_t x, const tit_near *n) {
    p[TIT_COLUMN] = (int32_t)x;
    p[TIT_UP_SIZE] = shorten(size_of(n->up));
    p[TIT_LEFT_SIZE] = shorten(size_of(n->left));
    p[TIT_UP] = (int32_t)n->up;
    p[TIT_LEFT] = (int32_t)n->left;
    p[TIT_LEFT_LESS_GUESS] = shorten(n->left - p[TIT_GRADIENT]);
    p[TIT_GRADIENT] = shorten(n->left + n->up - n->up_left);
    p[TIT_LEFT_SLOPE] = shorten(n->left - n->up_left);
    p[TIT_UP_SLOPE] = shorten(n->up_left - n->up);
    p[TIT_RIGHT_SLOPE] = shorten(n->up - n->up_right);
    p[TIT_UPPER_SLOPE] = shorten(n->up - n->up_up);
    p[TIT_OUTER_SLOPE] = shorten(n->left - n->left_left);
}

static ALWAYS_INLINE int32_t read_sample(plane_reader *r, uint32_t x, const tit_near *n, bool weighted, bool copies) {
    int32_t *p = r->properties;
    set_properties(p, x, n);
    int64_t guess = 0;
    if (weighted) {
        guess = tit_weighted_predict(&r->weighted, x, n, &p[TIT_WEIGHTED_ERROR]);
    }
    for (uint32_t i = 0; i < r->before_count; ++i) {
        p[TIT_BEFORE + i] = r->before[(size_t)x * r->before_count + i];
    }
    const tit_read_node *leaf = tit_tree_walk(r->tree->nodes, p);
    if (leaf->predictor != (uint8_t)TIT_PREDICT_WEIGHTED) {
        guess = predict((tit_predictor)leaf->predictor, n);
    }
    const uint32_t value = tit_symbols_next(r->symbols, leaf->next, r->in, copies);
    const int32_t sample = shorten((int64_t)tit_unpack_signed(value) * leaf->multiplier + leaf->value + guess);
    if (weighted) {
        tit_weighted_learn(&r->weighted, x, sample);
    }
    return sample;
}

/* Reads a row from column x up to but without end. */
static ALWAYS_INLINE void read_row(plane_reader *r, uint32_t y, int32_t *row, uint32_t x, uint32_t end, bool weighted,
                                   bool copies) {
    const tit_plane *p = r->plane;
    r->properties[TIT_ROW] = (int32_t)y;
    r->properties[TIT_GRADIENT] = 0;
    if (x > 0U) {
        const tit_near before = tit_near_at(p, row, x - 1U, y);
        r->properties[TIT_GRADIENT] = shorten(before.left + before.up - before.up_left);
    }
    if (y > 1U && p->width > 4U) {
        for (; x < 2U && x < end; ++x) {
            const tit_near n = tit_near_at(p, row, x, y);
            row[x] = read_sample(r, x, &n, weighted, copies);
        }
        for (; x < p->width - 2U && x < end; ++x) {
            const tit_near n = near_inside(row + x, p->stride);
            row[x] = read_sample(r, x, &n, weighted, copies);
        }
    }
    for (; x < end; ++x) {
        const tit_near n = tit_near_at(p, row, x, y);
        row[x] = read_sample(r, x, &n, weighted, copies);
    }
}

static __attribute__((noinline)) void read_row_plain(plane_reader *r, uint32_t y, int32_t *row, uint32_t x,
                                                     uint32_t end) {
    read_row(r, y, row, x, end, false, false);
}

static __attribute__((noinline)) void read_row_copies(plane_reader *r, uint32_t y, int32_t *row, uint32_t x,
                                                      uint32_t end) {
    read_row(r, y, row, x, end, false, true);
}

static __attribute__((noinline)) void read_row_weighted(plane_reader *r, uint32_t y, int32_t *row, uint32_t x,
                                                        uint32_t end) {
    read_row(r, y, row, x, end, true, false);
}

static __attribute__((noinline)) void read_row_weighted_copies(plane_reader *r, uint32_t y, int32_t *row, uint32_t x,
                                                               uint32_t end) {
    read_row(r, y, row, x, end, true, true);
}

/* Whether all leaves turn a number into the same sample, so that a copied number needs no way through the tree. */
static bool are_leaves_alike(const tit_read_tree *tree) {
    const tit_read_node *first = NULL;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property != TIT_READ_LEAF) {
            continue;
        }
        first = (first == NULL) ? n : first;
        if (n->predictor != first->predictor || n->value != 0 || n->multiplier != 1U) {
            return false;
        }
    }
    return first->predictor == (uint8_t)TIT_PREDICT_SELECT || first->predictor == (uint8_t)TIT_PREDICT_GRADIENT;
}

/*
 * The same as read_row for a tree with such leaves. Both predictors give the sample above wherever the one to the left
 * equals the one above that, so a run of copied zeros goes on as a copy of the row above.
 */
static __attribute__((noinline)) void read_row_runs(plane_reader *r, uint32_t y, int32_t *row) {
    const tit_plane *p = r->plane;
    const int32_t *up = row - ((y > 0U) ? p->stride : 0U);
    int32_t *properties = r->properties;
    const tit_predictor predictor = r->predictor;
    properties[TIT_ROW] = (int32_t)y;
    bool is_gradient_known = true; /* of the sample before, which one of the properties needs */
    properties[TIT_GRADIENT] = 0;
    for (uint32_t x = 0; x < p->width;) {
        if (r->symbols->copy_left == 0U) {
            if (!is_gradient_known) {
                const tit_near before = tit_near_at(p, row, x - 1U, y);
                properties[TIT_GRADIENT] = shorten(before.left + before.up - before.up_left);
                is_gradient_known = true;
            }
            const tit_near n =
                (y > 1U && x > 1U && x + 2U < p->width) ? near_inside(row + x, p->stride) : tit_near_at(p, row, x, y);
            row[x] = read_sample(r, x, &n, false, true);
            x += 1U;
            continue;
        }
        is_gradient_known = false;
        if (y > 0U && (x == 0U || row[x - 1U] == up[x - 1U])) {
            const uint32_t zeros = tit_symbols_zeros(r->symbols, p->width - x);
            if (zeros > 0U) {
                memcpy(row + x, up + x, zeros * sizeof *row);
                tit_symbols_skip_zeros(r->symbols, zeros);
                x += zeros;
                continue;
            }
        }
        const tit_near n = tit_near_at(p, row, x, y);
        row[x] = shorten(predict(predictor, &n) + tit_unpack_signed(tit_symbols_copy(r->symbols)));
        x += 1U;
    }
}

static bool are_alike(const tit_plane *a, const tit_plane *b) {
    return a->width == b->width && a->height == b->height && a->shift_x == b->shift_x && a->shift_y == b->shift_y;
}

/* Fills in, for a part of a row, what is asked about earlier planes of the same shape, the nearest one first. */
static void set_before(plane_reader *r, const tit_modular *m, uint32_t plane, uint32_t y, uint32_t from, uint32_t end) {
    uint32_t k = 0;
    for (uint32_t j = plane; j-- > 0U && k < r->before_count;) {
        const tit_plane *p = &m->planes[j];
        if (!are_alike(p, r->plane)) {
            continue;
        }
        const int32_t *row = p->data + (size_t)y * p->stride;
        for (uint32_t x = from; x < end; ++x) {
            const int64_t left = (x > 0U) ? row[x - 1U] : 0;
            const int64_t up = (y > 0U) ? *(row + x - p->stride) : left;
            const int64_t up_left = (x > 0U && y > 0U) ? *(row + x - 1 - p->stride) : left;
            const int64_t off = row[x] - clamped_gradient(left, up, up_left);
            int32_t *to = r->before + (size_t)x * r->before_count + k;
            to[0] = shorten(size_of(row[x]));
            to[1] = row[x];
            to[2] = shorten(size_of(off));
            to[3] = shorten(off);
        }
        k += TIT_BEFORE_PROPERTIES;
    }
}

static void read_part(plane_reader *r, const tit_modular *m, uint32_t plane, uint32_t y, int32_t *row, uint32_t x,
                      uint32_t end) {
    const bool copies = r->symbols->codes->copies;
    if (x >= end) {
        return;
    }
    if (r->before_count > 0U) {
        set_before(r, m, plane, y, x, end);
    }
    if (tit_tree_uses_weighted(r->tree)) {
        (copies ? read_row_weighted_copies : read_row_weighted)(r, y, row, x, end);
    } else {
        (copies ? read_row_copies : read_row_plain)(r, y, row, x, end);
    }
}

/* Whether all samples are the same and take no bits: one leaf that asks no neighbour, with a code of one symbol. */
static bool is_plane_flat(const plane_reader *r, int32_t *value) {
    const tit_read_node *leaf = &r->tree->nodes[0];
    const tit_codes *codes = r->symbols->codes;
    if (r->tree->count != 1U || leaf->predictor != (uint8_t)TIT_PREDICT_ZERO || codes->copies) {
        return false;
    }
    const int32_t symbol = codes->lone[leaf->next];
    if (symbol < 0 || symbol >= 1 << codes->configs[leaf->next].split) {
        return false;
    }
    *value = shorten((int64_t)tit_unpack_signed((uint32_t)symbol) * leaf->multiplier + leaf->value);
    return true;
}

static void fill_row(int32_t *row, uint32_t width, int32_t value) {
    for (uint32_t x = 0; x < width; ++x) {
        row[x] = value;
    }
}

/* Where the next row goes. When rows are handed on, those that it depends on move back to the start of the memory. */
static int32_t *next_row(const plane_reader *r, int32_t *row) {
    const tit_plane *p = r->plane;
    row += p->stride;
    if (r->sink != NULL && row == p->data + PASSING_ROWS * p->stride) {
        memcpy(p->data, row - ROWS_ABOVE * p->stride, ROWS_ABOVE * p->stride * sizeof *row);
        row = p->data + ROWS_ABOVE * p->stride;
    }
    return row;
}

/* Looks for a quicker way through a tree. */
static titellus_status open_sets(tit_guard *guard, const tit_modular *m, uint32_t plane, const tit_coding *coding,
                                 plane_reader *r) {
    const tit_plane *earlier[TIT_SET_BEFORE];
    uint32_t count = 0;
    for (uint32_t j = plane; j-- > 0U && count < r->tree->earlier && count < TIT_SET_BEFORE;) {
        if (are_alike(&m->planes[j], r->plane)) {
            earlier[count++] = &m->planes[j];
        }
    }
    return tit_set_reader_open(guard, r->plane, earlier, count, coding, r->tree, r->symbols, r->in,
                               tit_tree_uses_weighted(r->tree) ? &r->weighted : NULL, &r->by_sets);
}

static titellus_status read_rows(tit_guard *guard, plane_reader *r, const tit_modular *m, uint32_t plane) {
    const bool weighted = tit_tree_uses_weighted(r->tree);
    const bool copies = r->symbols->codes->copies;
    const bool has_runs = copies && !weighted && r->before_count == 0U && are_leaves_alike(r->tree);
    if (has_runs) {
        r->predictor = (tit_predictor)__builtin_ctz(r->tree->predictors);
    }
    int32_t value = 0;
    const bool is_flat = is_plane_flat(r, &value);
    int32_t *row = r->plane->data;
    for (uint32_t y = 0; y < r->plane->height; ++y) {
        if (is_flat) {
            fill_row(row, r->plane->width, value);
        } else if (has_runs) {
            read_row_runs(r, y, row);
        } else {
            if (weighted) {
                tit_weighted_next_row(&r->weighted);
            }
            uint32_t x = 0;
            if (r->by_sets != NULL) {
                read_part(r, m, plane, y, row, 0U, tit_set_reader_start(r->by_sets));
                x = tit_set_reader_row(r->by_sets, y, row);
            }
            read_part(r, m, plane, y, row, x, r->plane->width);
        }
        if (tit_in_failed(r->in)) {
            return TITELLUS_DAMAGED;
        }
        if (y % CANCEL_ROWS == 0U && !tit_guard_spend(guard, 0U)) {
            return tit_guard_status(guard);
        }
        if (r->sink != NULL) {
            r->sink->take(r->sink->context, y, row, 0U, r->plane->width);
        }
        row = next_row(r, row);
    }
    return TITELLUS_OK;
}

/* pruned has room for all nodes of the tree. */
static titellus_status read_plane(tit_guard *guard, tit_in *in, const tit_modular *m, uint32_t plane, uint32_t stream,
                                  const tit_coding *coding, tit_read_tree *pruned, tit_symbols *symbols,
                                  const tit_row_sink *sink) {
    plane_reader r = {.in = in, .symbols = symbols, .plane = &m->planes[plane], .sink = sink};
    r.tree = &coding->tree;
    if ((coding->tree.asked & (1U << TIT_CHANNEL | 1U << TIT_STREAM)) != 0U) {
        tit_tree_prune(&coding->tree, plane, stream, pruned);
        r.tree = pruned;
        if (!tit_guard_spend(guard, pruned->count)) {
            return tit_guard_status(guard);
        }
    }
    const uint64_t samples = (uint64_t)r.plane->width * r.plane->height;
    if (!tit_guard_spend(guard, samples * (1U + r.tree->height / TREE_HEIGHT_STEP + r.tree->earlier))) {
        return tit_guard_status(guard);
    }
    bool done = false;
    titellus_status status = tit_quick_read(guard, in, r.plane, coding, r.tree, symbols, sink, &done);
    if (done || status != TITELLUS_OK) {
        return status;
    }
    if (tit_tree_uses_weighted(r.tree)) {
        status = tit_weighted_open(guard, &m->weights, r.plane->width, &r.weighted);
    }
    if (r.tree->earlier > 0U && status == TITELLUS_OK) {
        r.before_count = r.tree->earlier * TIT_BEFORE_PROPERTIES;
        r.before = tit_guard_calloc(guard, (size_t)r.before_count * r.plane->width, sizeof *r.before);
        status = (r.before == NULL) ? tit_guard_status(guard) : TITELLUS_OK;
    }
    if (status == TITELLUS_OK) {
        status = open_sets(guard, m, plane, coding, &r);
    }
    if (status == TITELLUS_OK) {
        status = read_rows(guard, &r, m, plane);
    }
    tit_set_reader_close(guard, r.by_sets);
    tit_guard_free(guard, r.before);
    tit_weighted_close(guard, &r.weighted);
    return status;
}

static titellus_status read_with(tit_guard *guard, tit_in *in, const tit_modular *m, uint32_t count, uint32_t stream,
                                 uint32_t widest, uint64_t samples, const tit_coding *coding,
                                 const tit_row_sink *sink) {
    tit_read_tree pruned = {0};
    tit_symbols symbols;
    pruned.nodes = tit_guard_alloc(guard, coding->tree.count, sizeof *pruned.nodes);
    if (pruned.nodes == NULL) {
        return tit_guard_status(guard);
    }
    bool sparse = false;
    if (count == 1U) {
        tit_tree_prune(&coding->tree, 0U, stream, &pruned);
        sparse = are_leaves_alike(&pruned);
    }
    titellus_status status = tit_symbols_open(guard, &coding->codes, in, widest, samples, sparse, &symbols);
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (!tit_plane_is_empty(&m->planes[i])) {
            status = read_plane(guard, in, m, i, stream, coding, &pruned, &symbols, sink);
        }
    }
    if (status == TITELLUS_OK && (tit_in_failed(in) || !tit_symbols_ended(&symbols))) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    tit_guard_free(guard, pruned.nodes);
    return status;
}

/* Reads the samples of planes that have room for them, with the tree of the stream or that of the frame. */
static titellus_status read_samples(tit_guard *guard, tit_in *in, const tit_modular *m, uint32_t count, uint32_t stream,
                                    uint32_t widest, uint64_t samples, const tit_coding *shared,
                                    const tit_row_sink *sink) {
    if (m->shares_coding) {
        return (shared == NULL || shared->tree.count == 0U)
                   ? TITELLUS_DAMAGED
                   : read_with(guard, in, m, count, stream, widest, samples, shared, sink);
    }
    tit_coding own;
    const uint64_t most = LOCAL_NODES_LEAST + samples;
    titellus_status status = tit_coding_read(guard, in, (most > LOCAL_NODES) ? LOCAL_NODES : most, &own);
    if (status == TITELLUS_OK) {
        status = read_with(guard, in, m, count, stream, widest, samples, &own, sink);
        tit_coding_close(guard, &own);
    }
    return status;
}

titellus_status tit_modular_read_planes(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t count, uint32_t stream,
                                        const tit_coding *shared) {
    uint32_t widest = 0;
    uint64_t samples = 0;
    for (uint32_t i = 0; i < count; ++i) {
        tit_plane *p = &m->planes[i];
        if (tit_plane_is_empty(p)) {
            continue;
        }
        widest = (p->width > widest) ? p->width : widest;
        samples += (uint64_t)p->width * p->height;
        const titellus_status status = tit_plane_reserve(guard, p, false);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return (widest == 0U) ? TITELLUS_OK : read_samples(guard, in, m, count, stream, widest, samples, shared, NULL);
}

titellus_status tit_modular_read_first(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t count, uint32_t stream,
                                       const tit_coding *shared, tit_symbols *symbols) {
    uint32_t widest = 0;
    uint64_t samples = 0;
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < m->count; ++i) {
        widest = (m->planes[i].width > widest) ? m->planes[i].width : widest;
        if (i < count && status == TITELLUS_OK) {
            samples += (uint64_t)m->planes[i].width * m->planes[i].height;
            status = tit_plane_reserve(guard, &m->planes[i], false);
        }
    }
    tit_read_tree pruned = {.nodes = tit_guard_alloc(guard, shared->tree.count, sizeof *pruned.nodes)};
    if (pruned.nodes == NULL || status != TITELLUS_OK) {
        tit_guard_free(guard, pruned.nodes);
        return tit_guard_status(guard);
    }
    status = tit_symbols_open(guard, &shared->codes, in, widest, samples, false, symbols);
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        status = read_plane(guard, in, m, i, stream, shared, &pruned, symbols, NULL);
    }
    tit_guard_free(guard, pruned.nodes);
    return status;
}

titellus_status tit_modular_read_rows(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t stream,
                                      const tit_coding *shared, const tit_row_sink *sink) {
    tit_plane *p = &m->planes[0];
    const uint32_t height = p->height;
    p->height = PASSING_ROWS;
    const titellus_status status = tit_plane_reserve(guard, p, false);
    p->height = height;
    return (status == TITELLUS_OK)
               ? read_samples(guard, in, m, 1U, stream, p->width, (uint64_t)p->width * height, shared, sink)
               : status;
}
