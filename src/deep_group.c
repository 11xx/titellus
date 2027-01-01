#include "deep_group.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "cpu.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

#define ALWAYS_INLINE inline __attribute__((always_inline))

enum {
    GROUP = TIT_DEEP_GROUP,
    STRIDE = TIT_DEEP_STRIDE,
    CHANNELS = TIT_DEEP_CHANNELS,
    ALPHA = CHANNELS - 1,
    ALPHA_LIST = 1,
    VALUE_ZERO = 1 << 16, /* added to samples, which can be differences */
    VALUES = 2 * VALUE_ZERO,
    MOST_LISTED = 1 << 14,
    NOTED_FIRST = 8,
    LUMA = 13, /* the format's numbers for transforms: halvings of green and red, then of that and blue; */
    GREEN = 31, /* green, then red and blue less green */
};

static const tit_uint_config number_config = {.split = 4, .msb = 2, .lsb = 0};

tit_deep_groups tit_deep_groups_of(const tit_deep_photo *photo) {
    return (tit_deep_groups){
        .photo = photo,
        .channels = tit_frame_channels(&photo->frame),
        .columns = (photo->frame.width + GROUP - 1U) / GROUP,
        .count = tit_frame_group_count(&photo->frame),
    };
}

tit_extent tit_deep_extent(const tit_deep_groups *g, uint32_t index) {
    const tit_frame *f = &g->photo->frame;
    const uint32_t x = index % g->columns * GROUP;
    const uint32_t y = index / g->columns * GROUP;
    return (tit_extent){
        .x = x,
        .y = y,
        .width = (f->width - x < GROUP) ? f->width - x : GROUP,
        .height = (f->height - y < GROUP) ? f->height - y : GROUP,
    };
}

static uint32_t colours_of(const tit_deep_groups *g) {
    return g->photo->frame.is_grey ? 1U : 3U;
}

static uint32_t list_of(const tit_deep_groups *g, uint32_t channel) {
    return (channel < colours_of(g)) ? 0U : (uint32_t)ALPHA_LIST;
}

bool tit_deep_open_samples(tit_deep_samples *samples) {
    samples->memory = tit_new((size_t)CHANNELS * GROUP * STRIDE * sizeof *samples->memory);
    for (uint32_t c = 0; samples->memory != NULL && c < CHANNELS; ++c) {
        samples->channels[c] = samples->memory + (size_t)c * GROUP * STRIDE + TIT_DEEP_PADDING;
    }
    return samples->memory != NULL;
}

int32_t *tit_deep_channel(const tit_deep_groups *g, const tit_deep_samples *samples, uint32_t channel) {
    return samples->channels[(channel < colours_of(g)) ? channel : (uint32_t)ALPHA];
}

static void load_cells(const tit_deep_groups *g, const tit_extent *e, uint32_t y, int32_t *const rows[CHANNELS]) {
    const uint32_t *cells = g->photo->cells + (size_t)(e->y + y) * g->photo->frame.width + e->x;
    int32_t samples[CHANNELS] = {0};
    for (uint32_t x = 0; x < e->width; ++x) {
        if (x == 0U || cells[x] != cells[x - 1U]) {
            tit_deep_cell_samples(g->photo->deep, cells[x], samples);
        }
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            rows[c][x] = samples[c];
        }
    }
}

/* Reads samples as they are, of channels that the frame has. */
static void load_samples(const tit_deep_groups *g, const tit_deep_samples *samples, const tit_extent *e, uint32_t first,
                         uint32_t end) {
    const tit_frame *f = &g->photo->frame;
    for (uint32_t y = first; y < end; ++y) {
        int32_t *rows[CHANNELS];
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            rows[c] = samples->channels[c] + (size_t)y * STRIDE;
        }
        if (g->photo->cells != NULL) {
            load_cells(g, e, y, rows);
        } else {
            rows[1] = f->is_grey ? NULL : rows[1];
            rows[2] = f->is_grey ? NULL : rows[2];
            rows[ALPHA] = f->has_alpha ? rows[ALPHA] : NULL;
            tit_deep_load(g->photo->deep, e->x, e->y + y, e->width, rows);
        }
    }
}

void tit_deep_load_rows(const tit_deep_groups *g, const tit_deep_samples *samples, const tit_extent *e, uint32_t first,
                        uint32_t end) {
    load_samples(g, samples, e, first, end);
    for (uint32_t c = 0; c < g->channels; ++c) {
        const uint16_t *places = g->lists[list_of(g, c)].places;
        for (uint32_t y = first; places != NULL && y < end; ++y) {
            int32_t *row = tit_deep_channel(g, samples, c) + (size_t)y * STRIDE;
            for (uint32_t x = 0; x < e->width; ++x) {
                row[x] = places[row[x] + VALUE_ZERO];
            }
        }
    }
}

static int32_t clamped_gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    const int32_t v = left + up - up_left;
    return (v < low) ? low : (v > high) ? high : v;
}

static uint32_t size_bits(int32_t v) {
    return 32U - (uint32_t)__builtin_clz((uint32_t)abs(v) * 2U + 1U);
}

/* The rows of the colours. */
typedef struct colour_rows {
    const int32_t *at[3];
} colour_rows;

/* The same for pixels from x up to but without end, which are not the first. */
static void weigh_pixels(const colour_rows *rows, uint32_t x, uint32_t end, tit_transform_costs *costs) {
    for (; x < end; ++x) {
        int32_t change[3];
        for (uint32_t c = 0; c < 3U; ++c) {
            const int32_t *here = rows->at[c] + x;
            change[c] = here[0] - clamped_gradient(here[-1], here[-STRIDE], here[-STRIDE - 1]);
        }
        const int32_t orange = change[1] - change[0];
        const int32_t middle = change[0] + (orange >> 1);
        const int32_t blue = change[2] - middle;
        costs->green += size_bits(change[1]) + size_bits(change[0] - change[1]) + size_bits(change[2] - change[1]);
        costs->luma += size_bits(middle + (blue >> 1)) + size_bits(orange) + size_bits(blue);
    }
}

#if TIT_VECTORS
enum { LANES = 8 };

TIT_AVX2 static ALWAYS_INLINE __m256i load(const int32_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

/* The exponent of twice the size and one, as a float has it. */
TIT_AVX2 static ALWAYS_INLINE __m256i exponents(__m256i v) {
    const __m256i size = _mm256_abs_epi32(v);
    const __m256i odd = _mm256_sub_epi32(_mm256_add_epi32(size, size), _mm256_set1_epi32(-1));
    return _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(odd)), 23);
}

TIT_AVX2 static ALWAYS_INLINE uint64_t sum_sizes(__m256i exponents_of_three, uint32_t pixels) {
    enum { LESS = 3 * (127 - 1) }; /* what exponents of floats are more than sizes in bits */
    uint32_t lanes[LANES];
    uint64_t sum = 0;
    _mm256_storeu_si256((__m256i *)(void *)lanes, exponents_of_three);
    for (uint32_t i = 0; i < LANES; ++i) {
        sum += lanes[i];
    }
    return sum - (uint64_t)pixels * LESS;
}

/* The same as far as whole vectors go. Returns how far that is. */
TIT_AVX2 static uint32_t weigh_fast(const colour_rows *rows, uint32_t x, uint32_t end, tit_transform_costs *costs) {
    const uint32_t first = x;
    __m256i green = _mm256_setzero_si256();
    __m256i luma = _mm256_setzero_si256();
    for (; x + LANES <= end; x += LANES) {
        __m256i change[3];
        for (uint32_t c = 0; c < 3U; ++c) {
            const int32_t *here = rows->at[c] + x;
            const __m256i left = load(here - 1);
            const __m256i up = load(here - STRIDE);
            const __m256i slope = _mm256_sub_epi32(_mm256_add_epi32(left, up), load(here - STRIDE - 1));
            const __m256i guess =
                _mm256_max_epi32(_mm256_min_epi32(slope, _mm256_max_epi32(left, up)), _mm256_min_epi32(left, up));
            change[c] = _mm256_sub_epi32(load(here), guess);
        }
        const __m256i orange = _mm256_sub_epi32(change[1], change[0]);
        const __m256i middle = _mm256_add_epi32(change[0], _mm256_srai_epi32(orange, 1));
        const __m256i blue = _mm256_sub_epi32(change[2], middle);
        const __m256i brightness = _mm256_add_epi32(middle, _mm256_srai_epi32(blue, 1));
        green = _mm256_add_epi32(green, _mm256_add_epi32(exponents(change[1]), exponents(orange)));
        green = _mm256_add_epi32(green, exponents(_mm256_sub_epi32(change[2], change[1])));
        luma = _mm256_add_epi32(luma, _mm256_add_epi32(exponents(brightness), exponents(orange)));
        luma = _mm256_add_epi32(luma, exponents(blue));
    }
    costs->green += sum_sizes(green, x - first);
    costs->luma += sum_sizes(luma, x - first);
    return x;
}
#endif

void tit_deep_weigh(const tit_deep_samples *samples, uint32_t width, uint32_t first, uint32_t end, uint32_t step,
                    tit_transform_costs *costs) {
    for (uint32_t y = first; y < end; y += step) {
        const size_t at = (size_t)y * STRIDE;
        const colour_rows rows = {{samples->channels[0] + at, samples->channels[1] + at, samples->channels[2] + at}};
        uint32_t x = 1;
#if TIT_VECTORS
        if (tit_cpu_has_vectors()) {
            x = weigh_fast(&rows, x, width, costs);
        }
#endif
        weigh_pixels(&rows, x, width, costs);
    }
}

uint32_t tit_deep_cheaper(const tit_transform_costs *costs) {
    return (costs->luma < costs->green) ? LUMA : GREEN;
}

static ALWAYS_INLINE void transform_rows(const tit_deep_samples *samples, uint32_t width, uint32_t first_row,
                                         uint32_t end, uint32_t transform) {
    for (uint32_t y = first_row; y < end; ++y) {
        int32_t *restrict first = samples->channels[0] + (size_t)y * STRIDE;
        int32_t *restrict second = samples->channels[1] + (size_t)y * STRIDE;
        int32_t *restrict third = samples->channels[2] + (size_t)y * STRIDE;
        for (uint32_t x = 0; transform == GREEN && x < width; ++x) {
            const int32_t green = second[x];
            second[x] = first[x] - green;
            third[x] -= green;
            first[x] = green;
        }
        for (uint32_t x = 0; transform == LUMA && x < width; ++x) {
            const int32_t orange = second[x] - first[x];
            const int32_t middle = first[x] + (orange >> 1);
            const int32_t blue = third[x] - middle;
            first[x] = middle + (blue >> 1);
            second[x] = orange;
            third[x] = blue;
        }
    }
}

#if TIT_VECTORS
TIT_AVX2 static void transform_fast(const tit_deep_samples *samples, uint32_t width, uint32_t first, uint32_t end,
                                    uint32_t transform) {
    transform_rows(samples, width, first, end, transform);
}
#endif

void tit_deep_transform(const tit_deep_samples *samples, uint32_t width, uint32_t first, uint32_t end,
                        uint32_t transform) {
    if (transform == TIT_NO_TRANSFORM) {
        return;
    }
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        transform_fast(samples, width, first, end, transform);
        return;
    }
#endif
    transform_rows(samples, width, first, end, transform);
}

/* Differences of colours have a bit more than samples, a guess may miss by twice that, and there is a sign. */
uint32_t tit_deep_tokens(const tit_deep_groups *g) {
    uint32_t most = 0;
    for (uint32_t c = 0; c < g->channels; ++c) {
        const tit_value_list *list = &g->lists[list_of(g, c)];
        const uint32_t largest = (list->values != NULL) ? list->count - 1U : (uint32_t)g->photo->deep->most;
        most = (largest > most) ? largest : most;
    }
    return tit_tokenize(number_config, most * 8U).token + 1U;
}

/* What a thread sees of the values. */
typedef struct value_worker {
    tit_deep_samples samples;
    uint8_t *seen[TIT_DEEP_LISTS]; /* whether each value occurs, VALUE_ZERO behind it */
} value_worker;

typedef struct value_job {
    const tit_deep_groups *g;
    value_worker *workers;
    uint32_t threads;
    bool notes_all; /* groups */
    _Atomic bool failed;
} value_job;

/* One in NOTED_FIRST groups tells whether samples may have lists at all, and only then are the others looked at. */
static void note_values(void *context, uint32_t worker, uint32_t index) {
    value_job *j = context;
    value_worker *w = &j->workers[worker];
    if ((!j->notes_all && index % NOTED_FIRST != 0U) || atomic_load(&j->failed)) {
        return;
    }
    if (w->seen[0] == NULL) {
        w->seen[0] = tit_new_zeroed((size_t)TIT_DEEP_LISTS * VALUES, sizeof *w->seen[0]);
        if (w->seen[0] == NULL || !tit_deep_open_samples(&w->samples)) {
            atomic_store(&j->failed, true);
            return;
        }
        w->seen[ALPHA_LIST] = w->seen[0] + VALUES;
    }
    const tit_extent e = tit_deep_extent(j->g, index);
    load_samples(j->g, &w->samples, &e, 0U, e.height);
    for (uint32_t c = 0; c < j->g->channels; ++c) {
        uint8_t *seen = w->seen[list_of(j->g, c)] + VALUE_ZERO;
        for (uint32_t y = 0; y < e.height; ++y) {
            const int32_t *row = tit_deep_channel(j->g, &w->samples, c) + (size_t)y * STRIDE;
            for (uint32_t x = 0; x < e.width; ++x) {
                seen[row[x]] = 1U;
            }
        }
    }
}

/* What the threads have seen of the values for a list. */
typedef struct seen_values {
    const uint8_t *all;
    uint32_t count;
    uint32_t first;
    uint32_t last;
} seen_values;

static seen_values sum_seen(const value_job *j, uint32_t index) {
    seen_values s = {.first = VALUES};
    uint8_t *all = NULL;
    for (uint32_t i = 0; i < j->threads; ++i) {
        const uint8_t *seen = j->workers[i].seen[index];
        for (uint32_t k = 0; seen != NULL && all != NULL && k < VALUES; ++k) {
            all[k] |= seen[k];
        }
        all = (all == NULL) ? j->workers[i].seen[index] : all;
    }
    for (uint32_t k = 0; k < VALUES; ++k) {
        if (all[k] != 0U) {
            s.first = (s.first == VALUES) ? k : s.first;
            s.last = k;
            s.count += 1U;
        }
    }
    s.all = all;
    return s;
}

/* Whether values occur so seldom that a list pays. */
static bool are_sparse(const seen_values *s) {
    enum { SPARSE = 2 }; /* so many values that are possible for each one that occurs */
    return s->count <= MOST_LISTED && (s->last - s->first + 1U) / SPARSE >= s->count;
}

/* Lists the values that the threads have seen, if it pays. False when memory runs out. */
static bool make_list(const value_job *j, uint32_t index, tit_value_list *list) {
    const seen_values seen = sum_seen(j, index);
    const uint64_t area = (uint64_t)j->g->photo->frame.width * j->g->photo->frame.height;
    if (seen.count < 2U || !are_sparse(&seen) || area < seen.count) {
        return true;
    }
    list->values = tit_new(seen.count * sizeof *list->values);
    list->places = tit_new_zeroed(VALUES, sizeof *list->places);
    if (list->values == NULL || list->places == NULL) {
        return false;
    }
    for (uint32_t value = seen.first; value <= seen.last; ++value) {
        if (seen.all[value] != 0U) {
            list->places[value] = (uint16_t)list->count;
            list->values[list->count++] = (int32_t)value - VALUE_ZERO;
        }
    }
    list->step = (int32_t)((seen.last - seen.first + (seen.count - 1U) / 2U) / (seen.count - 1U));
    return true;
}

/* Channels with a list, counted from the first one. Those of the colours have one all together, or none. */
static uint32_t count_listed(const tit_deep_groups *g) {
    uint32_t listed = 0;
    for (uint32_t c = 0; c < g->channels; ++c) {
        listed += (g->lists[list_of(g, c)].values != NULL) ? 1U : 0U;
    }
    return listed;
}

static void count_lists(tit_deep_groups *g) {
    g->listed = count_listed(g);
    g->step = g->lists[(g->lists[0].values != NULL) ? 0U : (uint32_t)ALPHA_LIST].step;
}

/* Lists all multiples of what a byte stands for, where samples are known to be such, without a look at them. */
static bool list_bytes(tit_deep_groups *g) {
    const int32_t scale = g->photo->deep->scale;
    for (uint32_t i = 0; i < (g->photo->frame.has_alpha ? TIT_DEEP_LISTS : 1U); ++i) {
        tit_value_list *list = &g->lists[i];
        *list = (tit_value_list){.count = UINT8_MAX + 1U, .step = scale};
        list->values = tit_new(list->count * sizeof *list->values);
        list->places = tit_new_zeroed(VALUES, sizeof *list->places);
        if (list->values == NULL || list->places == NULL) {
            return false;
        }
        for (uint32_t k = 0; k < list->count; ++k) {
            list->values[k] = (int32_t)k * scale;
            list->places[VALUE_ZERO + list->values[k]] = (uint16_t)k;
        }
    }
    count_lists(g);
    return true;
}

bool tit_deep_list_values(tit_deep_groups *g, tit_pool *pool, bool in_haste) {
    if (in_haste && g->photo->cells == NULL && g->photo->deep->scale > 1) {
        return list_bytes(g);
    }
    const uint32_t lists = g->photo->frame.has_alpha ? TIT_DEEP_LISTS : 1U;
    value_job j = {.g = g, .threads = tit_pool_threads(pool)};
    j.workers = tit_new_zeroed(j.threads, sizeof *j.workers);
    if (j.workers == NULL) {
        return false;
    }
    tit_pool_run(pool, g->count, note_values, &j);
    bool may_have = false;
    for (uint32_t i = 0; i < lists && !atomic_load(&j.failed); ++i) {
        const seen_values seen = sum_seen(&j, i);
        may_have = may_have || are_sparse(&seen);
    }
    bool ok = true;
    if (may_have) {
        j.notes_all = true;
        tit_pool_run(pool, g->count, note_values, &j);
        for (uint32_t i = 0; ok && i < lists && !atomic_load(&j.failed); ++i) {
            ok = make_list(&j, i, &g->lists[i]);
        }
    }
    count_lists(g);
    for (uint32_t i = 0; i < j.threads; ++i) {
        tit_drop(j.workers[i].samples.memory);
        tit_drop(j.workers[i].seen[0]);
    }
    tit_drop(j.workers);
    return ok && !atomic_load(&j.failed);
}

void tit_deep_drop_lists(tit_deep_groups *g) {
    for (uint32_t i = 0; i < TIT_DEEP_LISTS; ++i) {
        tit_drop(g->lists[i].values);
        tit_drop(g->lists[i].places);
        g->lists[i] = (tit_value_list){0};
    }
}

/* The lists belong to the first stream, and make room before the channels one by one. */
static void put_header(const tit_deep_groups *g, tit_bits *out, uint32_t transform, bool has_lists) {
    static const tit_u32 count_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 8U}};
    static const tit_u32 values_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    static const tit_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    const uint32_t listed = has_lists ? g->listed : 0U;
    tit_put(out, 3U, 2U); /* the shared tree and the usual constants */
    tit_put_u32(out, &count_field, listed + ((transform != TIT_NO_TRANSFORM) ? 1U : 0U));
    uint32_t before = 0;
    for (uint32_t c = 0; listed > 0U && c < g->channels; ++c) {
        const tit_value_list *list = &g->lists[list_of(g, c)];
        if (list->values != NULL) {
            tit_put(out, 1U, 2U); /* a palette */
            tit_put(out, (uint64_t)(before + c) << 2U, 5U); /* of this channel, behind the lists so far */
            tit_put(out, 0U, 2U); /* and no other */
            tit_put_u32(out, &values_field, list->count);
            tit_put(out, 0U, 6U); /* no differences, no prediction */
            before += 1U;
        }
    }
    if (transform != TIT_NO_TRANSFORM) {
        tit_put(out, 0U, 2U); /* a colour transform */
        tit_put(out, (uint64_t)listed << 2U, 5U); /* of the first channels behind the lists */
        tit_put_u32(out, &transform_field, transform);
    }
}

void tit_deep_put_header(const tit_deep_groups *g, tit_bits *out, uint32_t transform) {
    put_header(g, out, transform, false);
}

/* The lists, the last one first, as each was put before all others. */
static bool push_lists(const tit_deep_groups *g, uint32_t context, tit_symbols *symbols) {
    for (uint32_t c = g->channels; c-- > 0U;) {
        const tit_value_list *list = &g->lists[list_of(g, c)];
        if (!tit_symbols_reserve(symbols, list->count)) {
            return false;
        }
        for (uint32_t i = 0; i < list->count; ++i) {
            const int32_t before = (i > 0U) ? list->values[i - 1U] : 0;
            tit_push(symbols, context, number_config, tit_pack_signed(list->values[i] - before - g->step));
        }
    }
    return true;
}

static void grow_tree(const tit_deep_groups *g, const tit_deep_shared *s, tit_tree *tree) {
    uint32_t last = UINT32_MAX;
    const bool is_alone = g->channels == 1U && g->listed == 0U; /* no question comes before those for its samples */
    if (is_alone) {
        (void)tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, 0U); /* the place of the first node */
    }
    /* Lists are told by their stream, or by their channels where all is in one stream. */
    const uint32_t lists_before = (g->count == 1U) ? g->listed : 0U;
    if (g->listed > 0U) {
        last = (g->count == 1U) ? tit_add_question(tree, TIT_CHANNEL, (int32_t)g->listed - 1)
                                : tit_add_question(tree, TIT_STREAM, 0);
        const uint32_t leaf = tit_add_leaf(tree, TIT_PREDICT_LEFT, g->step, (uint8_t)(s->contexts - 1U));
        tree->nodes[last].data.question.below = (uint16_t)leaf;
    }
    for (uint32_t c = 0; c < g->channels; ++c) {
        if (c + 1U < g->channels) { /* later channels are asked for first */
            const uint32_t question = tit_add_question(tree, TIT_CHANNEL, (int32_t)(lists_before + c));
            if (last != UINT32_MAX) {
                tree->nodes[last].data.question.above = (uint16_t)question;
            }
            last = question;
        }
        const uint32_t part = s->add_channel(s->context, tree, c);
        if (c + 1U < g->channels) {
            tree->nodes[last].data.question.below = (uint16_t)part;
        } else if (last != UINT32_MAX) {
            tree->nodes[last].data.question.above = (uint16_t)part;
        }
        if (is_alone) {
            tree->nodes[0] = tree->nodes[part];
        }
    }
}

/* Puts the symbols of the lists before those of the only group. */
static bool put_before(tit_symbols *lists, tit_symbols *group) {
    if (!tit_symbols_reserve(lists, group->count)) {
        return false;
    }
    memcpy(lists->items + lists->count, group->items, group->count * sizeof *group->items);
    lists->count += group->count;
    tit_drop(group->items);
    group->items = lists->items;
    group->count = lists->count;
    lists->items = NULL;
    return true;
}

bool tit_deep_put_shared(const tit_deep_groups *g, tit_pool *pool, const tit_deep_shared *shared, tit_bits *out) {
    const tit_deep_shared *s = shared;
    tit_symbols lists = {.counts = s->counts};
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_tree *tree = tit_new(sizeof *tree);
    uint8_t *map = tit_new(TIT_TREE_LEAVES);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && tree != NULL && map != NULL && tit_bits_reserve(out, 64U) &&
              push_lists(g, s->contexts - 1U, &lists) && tit_group_contexts(s->codes, s->counts, s->contexts, false);
    if (ok) {
        tree->count = 0;
        grow_tree(g, s, tree);
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, tree, map, &leaves, scratch);
    }
    if (ok) {
        for (uint32_t i = 0; i < leaves; ++i) {
            map[i] = s->codes->map[map[i]];
        }
        const tit_stream_kind kind = {.map = map, .contexts = leaves, .config = number_config};
        ok = tit_put_codes(out, pool, s->codes, s->counts, s->contexts, &kind, scratch) && tit_bits_reserve(out, 64U);
    }
    if (ok && s->lone == NULL) {
        put_header(g, out, TIT_NO_TRANSFORM, true);
        ok = tit_put_symbols(out, s->codes, &lists); /* some readers want the state even of a stream without any */
        tit_align(out);
    } else if (ok) {
        put_header(g, out, s->transform, true);
        ok = put_before(&lists, s->lone);
    }
    tit_drop(lists.items);
    tit_drop(map);
    tit_drop(tree);
    tit_drop(scratch);
    return ok;
}
