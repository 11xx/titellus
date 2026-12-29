#include "photo_deep.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "memory.h"
#include "read_weighted.h"
#include "symbols.h"

enum {
    GROUP = 256,
    CHANNELS = TIT_DEEP_CHANNELS,
    LEVELS = 38, /* of the largest error nearby: two for each time that it doubles, up to what trees can ask for */
    VALUES_CONTEXT = CHANNELS * LEVELS, /* of the lists of values */
    CONTEXTS,
    LISTS = 2, /* one for all colours and one for alpha */
    ALPHA_LIST = 1,
    VALUE_ZERO = 1 << 16, /* added to samples, which can be differences */
    VALUES = 2 * VALUE_ZERO,
    MOST_LISTED = 1 << 14,
    PROBED_GROUPS = 32, /* at least, whose numbers the codes are made for */
    PROBED_SHARE = 8, /* and one in so many of the others */
    PROBED_ROWS = 8, /* one in so many rows chooses the transform of a group */
    LUMA = 13, /* the format's numbers for transforms: halvings of green and red, then of that and blue; */
    GREEN = 31, /* green, then red and blue less green */
    NO_TRANSFORM = 0,
    ROWS = 3, /* that a guess needs */
    PADDING = 2,
};

static const tit_uint_config number_config = {.split = 4, .msb = 2, .lsb = 0};

/*
 * The values that occur, in their order. Samples that use few of those that their bits allow, such as those of 8 bits
 * in a picture of 16, are written as places in this list, which differ as little as the 8 bits did.
 */
typedef struct value_list {
    int32_t *values; /* or null when samples are written as they are */
    uint32_t count;
    int32_t step; /* from one to the next, about */
    uint16_t *places; /* of each value, VALUE_ZERO behind it */
} value_list;

typedef struct photo_worker {
    int32_t *loaded[CHANNELS]; /* the samples of a group */
    uint64_t *seen[LISTS]; /* a bit for each value, VALUE_ZERO behind it */
    tit_symbols symbols[TIT_STREAMS_AT_ONCE];
    tit_counts *counts;
    tit_weighted weighted;
    bool is_open;
} photo_worker;

typedef struct photo_job {
    const tit_deep_photo *photo;
    uint32_t channels;
    uint32_t columns;
    uint32_t count; /* of groups */
    uint32_t probes;
    uint32_t threads;
    photo_worker *workers;
    tit_weights weights;
    int32_t limits[LEVELS - 1]; /* an error is on the level that says how many of these it is greater than */
    value_list lists[LISTS];
    uint32_t listed; /* channels that have a list */
    int32_t step; /* that is taken for that of all lists */
    tit_symbols *kept; /* of the groups that were probed */
    uint8_t *kinds; /* and their transforms */
    tit_codes codes;
    tit_bits *groups;
    _Atomic bool failed;
} photo_job;

typedef struct extent {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} extent;

static extent extent_of(const photo_job *j, uint32_t index) {
    const tit_frame *f = &j->photo->frame;
    const uint32_t x = index % j->columns * GROUP;
    const uint32_t y = index / j->columns * GROUP;
    return (extent){
        .x = x,
        .y = y,
        .width = (f->width - x < GROUP) ? f->width - x : GROUP,
        .height = (f->height - y < GROUP) ? f->height - y : GROUP,
    };
}

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static photo_worker *open_worker(photo_job *j, uint32_t worker) {
    photo_worker *w = &j->workers[worker];
    if (w->is_open) {
        return w;
    }
    int32_t *samples = tit_new((size_t)CHANNELS * GROUP * GROUP * sizeof *samples);
    w->counts = tit_new_zeroed(1U, sizeof *w->counts);
    w->seen[0] = tit_new_zeroed((size_t)LISTS * VALUES / 64U, sizeof *w->seen[0]);
    bool ok = samples != NULL && w->counts != NULL && w->seen[0] != NULL;
    w->seen[ALPHA_LIST] = ok ? w->seen[0] + VALUES / 64U : NULL;
    for (uint32_t c = 0; ok && c < CHANNELS; ++c) {
        w->loaded[c] = samples + (size_t)c * GROUP * GROUP;
    }
    w->weighted = (tit_weighted){.weights = &j->weights};
    for (uint32_t i = 0; i < 2U; ++i) {
        w->weighted.sizes[i] = tit_new(GROUP * sizeof *w->weighted.sizes[i]);
        w->weighted.errors[i] = tit_new(GROUP * sizeof *w->weighted.errors[i]);
        ok = ok && w->weighted.sizes[i] != NULL && w->weighted.errors[i] != NULL;
    }
    if (!ok) {
        atomic_store(&j->failed, true);
        return NULL;
    }
    w->is_open = true;
    return w;
}

static void load_cells(const photo_job *j, const extent *e, uint32_t y, int32_t *const rows[CHANNELS]) {
    const uint32_t *cells = j->photo->cells + (size_t)(e->y + y) * j->photo->frame.width + e->x;
    int32_t samples[CHANNELS] = {0};
    for (uint32_t x = 0; x < e->width; ++x) {
        if (x == 0U || cells[x] != cells[x - 1U]) {
            tit_deep_cell_samples(j->photo->deep, cells[x], samples);
        }
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            rows[c][x] = samples[c];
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

/* What the changes from pixel to pixel take with each transform, about. */
static uint32_t choose_transform(const photo_worker *w, const extent *e) {
    uint64_t green_cost = 0;
    uint64_t luma_cost = 0;
    for (uint32_t y = PROBED_ROWS / 2U; y < e->height; y += PROBED_ROWS) {
        const size_t at = (size_t)y * GROUP;
        for (uint32_t x = 1; x < e->width; ++x) {
            int32_t change[3];
            for (uint32_t c = 0; c < 3U; ++c) {
                const int32_t *here = w->loaded[c] + at + x;
                change[c] = here[0] - clamped_gradient(here[-1], here[-GROUP], here[-GROUP - 1]);
            }
            const int32_t orange = change[1] - change[0];
            const int32_t middle = change[0] + (orange >> 1);
            const int32_t blue = change[2] - middle;
            green_cost += size_bits(change[1]) + size_bits(change[0] - change[1]) + size_bits(change[2] - change[1]);
            luma_cost += size_bits(middle + (blue >> 1)) + size_bits(orange) + size_bits(blue);
        }
    }
    return (luma_cost < green_cost) ? LUMA : GREEN;
}

static void transform(const photo_worker *w, const extent *e, uint32_t kind) {
    for (uint32_t y = 0; y < e->height; ++y) {
        int32_t *restrict first = w->loaded[0] + (size_t)y * GROUP;
        int32_t *restrict second = w->loaded[1] + (size_t)y * GROUP;
        int32_t *restrict third = w->loaded[2] + (size_t)y * GROUP;
        for (uint32_t x = 0; x < e->width; ++x) {
            if (kind == GREEN) {
                const int32_t green = second[x];
                second[x] = first[x] - green;
                third[x] -= green;
                first[x] = green;
            } else {
                const int32_t orange = second[x] - first[x];
                const int32_t middle = first[x] + (orange >> 1);
                const int32_t blue = third[x] - middle;
                first[x] = middle + (blue >> 1);
                second[x] = orange;
                third[x] = blue;
            }
        }
    }
}

static uint32_t colours_of(const photo_job *j) {
    return j->photo->frame.is_grey ? 1U : 3U;
}

/* Where a channel of the file is among those that are loaded, whose last one is alpha. */
static uint32_t loaded_channel(const photo_job *j, uint32_t channel) {
    return (channel < colours_of(j)) ? channel : CHANNELS - 1U;
}

static uint32_t list_of(const photo_job *j, uint32_t channel) {
    return (channel < colours_of(j)) ? 0U : (uint32_t)ALPHA_LIST;
}

static void load_samples(const photo_job *j, const photo_worker *w, const extent *e) {
    for (uint32_t y = 0; y < e->height; ++y) {
        int32_t *rows[CHANNELS];
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            rows[c] = w->loaded[c] + (size_t)y * GROUP;
        }
        if (j->photo->cells != NULL) {
            load_cells(j, e, y, rows);
        } else {
            tit_deep_load(j->photo->deep, e->x, e->y + y, e->width, rows);
        }
    }
}

/* Reads a group and transforms it, but for grey. Gives the transform. */
static uint32_t load_group(const photo_job *j, const photo_worker *w, const extent *e) {
    load_samples(j, w, e);
    for (uint32_t c = 0; c < j->channels; ++c) {
        const uint16_t *places = j->lists[list_of(j, c)].places;
        int32_t *samples = w->loaded[loaded_channel(j, c)];
        for (uint32_t y = 0; places != NULL && y < e->height; ++y) {
            for (uint32_t x = 0; x < e->width; ++x) {
                int32_t *sample = samples + (size_t)y * GROUP + x;
                *sample = places[*sample + VALUE_ZERO];
            }
        }
    }
    if (j->photo->frame.is_grey) {
        return NO_TRANSFORM;
    }
    const uint32_t kind = choose_transform(w, e);
    transform(w, e, kind);
    return kind;
}

/* Two levels for each time that an error doubles, found from its highest bits. */
static uint32_t level_of(const photo_job *j, int32_t error) {
    const int32_t size = abs(error);
    uint32_t level = (size < 2) ? 0U : 2U * (31U - (uint32_t)__builtin_clz((uint32_t)size)) - 1U;
    level = (level > LEVELS - 1U) ? LEVELS - 1U : level;
    while (level > 0U && size <= j->limits[level - 1U]) {
        level -= 1U;
    }
    while (level < LEVELS - 1U && size > j->limits[level]) {
        level += 1U;
    }
    return level;
}

static void set_limits(photo_job *j) {
    for (uint32_t i = 0; i < LEVELS - 1U; ++i) { /* 0, 2, 3, 4, 6, 8, 12 and so on, in eighths */
        j->limits[i] = (i == 0U) ? 0 : (int32_t)((((i % 2U) != 0U) ? 2U : 3U) << ((i - 1U) / 2U));
    }
}

/* Appends the numbers of a channel to symbols, for which there is room. */
static void push_channel(const photo_job *j, photo_worker *w, const extent *e, uint32_t loaded, uint32_t channel,
                         tit_symbols *symbols) {
    tit_weighted *guess = &w->weighted;
    guess->width = e->width;
    for (uint32_t i = 0; i < 2U; ++i) {
        memset(guess->sizes[i], 0, e->width * sizeof *guess->sizes[i]);
        memset(guess->errors[i], 0, e->width * sizeof *guess->errors[i]);
    }
    const uint32_t width = e->width;
    for (uint32_t y = 0; y < e->height; ++y) {
        const int32_t *here = w->loaded[loaded] + (size_t)y * GROUP;
        const int32_t *up = (y > 0U) ? here - GROUP : NULL;
        const int32_t *up_up = (y > 1U) ? up - GROUP : up;
        for (uint32_t x = 0; x < width; ++x) {
            tit_near near;
            near.left = (x > 0U) ? here[x - 1U] : (up != NULL) ? up[x] : 0;
            near.up = (up != NULL) ? up[x] : near.left;
            near.up_left = (x > 0U && up != NULL) ? up[x - 1U] : near.left;
            near.up_right = (up != NULL && x + 1U < width) ? up[x + 1U] : near.up;
            near.up_up = (up_up != NULL && y > 1U) ? up_up[x] : near.up;
            near.left_left = near.left; /* these two do not matter to this guess */
            near.up_right_right = near.up_right;
            int32_t error;
            const int64_t guessed = tit_weighted_predict(guess, x, &near, &error);
            tit_weighted_learn(guess, x, here[x]);
            tit_push(symbols, channel * LEVELS + level_of(j, error), number_config,
                     tit_pack_signed((int32_t)(here[x] - guessed)));
        }
        tit_weighted_next_row(guess);
    }
}

/* Makes symbols of a group. Gives the transform. */
static bool number_group(const photo_job *j, photo_worker *w, uint32_t index, tit_symbols *symbols, uint8_t *kind) {
    const extent e = extent_of(j, index);
    symbols->count = 0;
    symbols->counts = w->counts;
    if (!tit_symbols_reserve(symbols, (size_t)e.width * e.height * j->channels)) {
        return false;
    }
    *kind = (uint8_t)load_group(j, w, &e);
    for (uint32_t c = 0; c < j->channels; ++c) {
        push_channel(j, w, &e, loaded_channel(j, c), c, symbols);
    }
    return true;
}

static void note_values(void *context, uint32_t worker, uint32_t index) {
    photo_job *j = context;
    photo_worker *w = open_worker(j, worker);
    const extent e = extent_of(j, index);
    if (w == NULL) {
        return;
    }
    load_samples(j, w, &e);
    for (uint32_t c = 0; c < j->channels; ++c) {
        uint64_t *seen = w->seen[list_of(j, c)];
        for (uint32_t y = 0; y < e.height; ++y) {
            const int32_t *row = w->loaded[loaded_channel(j, c)] + (size_t)y * GROUP;
            for (uint32_t x = 0; x < e.width; ++x) {
                const uint32_t value = (uint32_t)(row[x] + VALUE_ZERO);
                seen[value / 64U] |= UINT64_C(1) << (value % 64U);
            }
        }
    }
}

/* Lists the values that the threads have seen, if it pays. False when memory runs out. */
static bool make_list(const photo_job *j, uint32_t index, value_list *list) {
    enum { SPARSE = 2 }; /* so many values that are possible for each one that occurs */
    uint64_t *all = NULL;
    uint32_t count = 0;
    uint32_t first = VALUES;
    uint32_t last = 0;
    for (uint32_t i = 0; i < j->threads; ++i) {
        const photo_worker *w = &j->workers[i];
        for (uint32_t k = 0; w->is_open && all != NULL && k < VALUES / 64U; ++k) {
            all[k] |= w->seen[index][k];
        }
        all = (w->is_open && all == NULL) ? w->seen[index] : all;
    }
    for (uint32_t k = 0; k < VALUES / 64U; ++k) {
        if (all[k] != 0U) {
            first = (first == VALUES) ? k * 64U + (uint32_t)__builtin_ctzll(all[k]) : first;
            last = k * 64U + 63U - (uint32_t)__builtin_clzll(all[k]);
            count += (uint32_t)__builtin_popcountll(all[k]);
        }
    }
    const uint64_t area = (uint64_t)j->photo->frame.width * j->photo->frame.height;
    if (count < 2U || count > MOST_LISTED || (last - first + 1U) / SPARSE < count || area < count) {
        return true;
    }
    list->values = tit_new(count * sizeof *list->values);
    list->places = tit_new_zeroed(VALUES, sizeof *list->places);
    if (list->values == NULL || list->places == NULL) {
        return false;
    }
    for (uint32_t value = first; value <= last; ++value) {
        if ((all[value / 64U] >> (value % 64U) & 1U) != 0U) {
            list->places[value] = (uint16_t)list->count;
            list->values[list->count++] = (int32_t)value - VALUE_ZERO;
        }
    }
    list->step = (int32_t)((last - first + (count - 1U) / 2U) / (count - 1U));
    return true;
}

static void probe_group(void *context, uint32_t worker, uint32_t index) {
    photo_job *j = context;
    photo_worker *w = open_worker(j, worker);
    const uint32_t group = (uint32_t)((uint64_t)index * j->count / j->probes);
    if (w != NULL && !number_group(j, w, group, &j->kept[group], &j->kinds[group])) {
        atomic_store(&j->failed, true);
    }
}

/* Channels with a list, counted from the first one. Those of the colours have one all together, or none. */
static uint32_t count_listed(const photo_job *j) {
    uint32_t listed = 0;
    for (uint32_t c = 0; c < j->channels; ++c) {
        listed += (j->lists[list_of(j, c)].values != NULL) ? 1U : 0U;
    }
    return listed;
}

/* The start of a stream. The lists belong to the first one, and make room before the channels one by one. */
static void put_header(const photo_job *j, tit_bits *out, uint32_t kind, bool has_lists) {
    static const tit_u32 count_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 8U}};
    static const tit_u32 values_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    static const tit_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    const uint32_t listed = has_lists ? j->listed : 0U;
    tit_put(out, 3U, 2U); /* the shared tree and the usual constants */
    tit_put_u32(out, &count_field, listed + ((kind != NO_TRANSFORM) ? 1U : 0U));
    uint32_t before = 0;
    for (uint32_t c = 0; listed > 0U && c < j->channels; ++c) {
        const value_list *list = &j->lists[list_of(j, c)];
        if (list->values != NULL) {
            tit_put(out, 1U, 2U); /* a palette */
            tit_put(out, (uint64_t)(before + c) << 2U, 5U); /* of this channel, behind the lists so far */
            tit_put(out, 0U, 2U); /* and no other */
            tit_put_u32(out, &values_field, list->count);
            tit_put(out, 0U, 6U); /* no differences, no prediction */
            before += 1U;
        }
    }
    if (kind != NO_TRANSFORM) {
        tit_put(out, 0U, 2U); /* a colour transform */
        tit_put(out, (uint64_t)listed << 2U, 5U); /* of the first channels behind the lists */
        tit_put_u32(out, &transform_field, kind);
    }
}

/* The lists, the last one first, as each was put before all others. */
static bool push_lists(const photo_job *j, tit_symbols *symbols) {
    for (uint32_t c = j->channels; c-- > 0U;) {
        const value_list *list = &j->lists[list_of(j, c)];
        if (!tit_symbols_reserve(symbols, list->count)) {
            return false;
        }
        for (uint32_t i = 0; i < list->count; ++i) {
            const int32_t before = (i > 0U) ? list->values[i - 1U] : 0;
            tit_push(symbols, VALUES_CONTEXT, number_config, tit_pack_signed(list->values[i] - before - j->step));
        }
    }
    return true;
}

static void write_groups(void *context, uint32_t worker, uint32_t index) {
    photo_job *j = context;
    photo_worker *w = open_worker(j, worker);
    const uint32_t first = index * TIT_STREAMS_AT_ONCE;
    const uint32_t count = (j->count - first < TIT_STREAMS_AT_ONCE) ? j->count - first : TIT_STREAMS_AT_ONCE;
    tit_bits *out[TIT_STREAMS_AT_ONCE] = {NULL};
    const tit_symbols *symbols[TIT_STREAMS_AT_ONCE] = {NULL};
    bool ok = w != NULL && !atomic_load(&j->failed);
    for (uint32_t i = 0; ok && i < count; ++i) {
        const uint32_t group = first + i;
        out[i] = &j->groups[group];
        symbols[i] = &j->kept[group];
        if (symbols[i]->items == NULL) {
            symbols[i] = &w->symbols[i];
            ok = number_group(j, w, group, &w->symbols[i], &j->kinds[group]);
        }
        ok = ok && tit_bits_reserve(out[i], 64U);
        if (ok && j->count > 1U) { /* that of a lone group stands before its lists */
            put_header(j, out[i], j->kinds[group], false);
        }
    }
    if (!ok || !tit_put_streams(out, &j->codes, symbols, count)) {
        atomic_store(&j->failed, true);
        return;
    }
    for (uint32_t i = 0; j->count > 1U && i < count; ++i) { /* a lone group goes on where the codes end */
        tit_align(out[i]);
        tit_drop(j->kept[first + i].items);
        j->kept[first + i].items = NULL;
    }
}

/* The part of the tree for errors from one of the limits to another, with their signs. */
static uint32_t add_errors(const photo_job *j, tit_tree *tree, uint32_t channel, int32_t low, int32_t high) {
    if (low == high) { /* a range between limits, those below 0 having numbers below 0 */
        const uint32_t level = (uint32_t)abs(low);
        return tit_add_leaf(tree, TIT_PREDICT_WEIGHTED, 0, (uint8_t)(channel * LEVELS + level));
    }
    const int32_t middle = low + (high - low) / 2; /* the last range that goes below */
    const int32_t threshold = (middle >= 0) ? j->limits[middle] : -j->limits[-middle - 1] - 1;
    const uint32_t question = tit_add_question(tree, TIT_WEIGHTED_ERROR, threshold);
    const uint32_t below = add_errors(j, tree, channel, low, middle);
    const uint32_t above = add_errors(j, tree, channel, middle + 1, high);
    tree->nodes[question].data.question.below = (uint16_t)below;
    tree->nodes[question].data.question.above = (uint16_t)above;
    return question;
}

/* Levels that no number was on are left out at both ends. */
static uint32_t highest_level(const tit_counts *counts, uint32_t channel) {
    uint32_t highest = 0;
    for (uint32_t level = 0; level < LEVELS; ++level) {
        for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
            highest = (counts->of[channel * LEVELS + level][t] != 0U) ? level : highest;
        }
    }
    return highest;
}

static void grow_tree(const photo_job *j, const tit_counts *counts, tit_tree *tree) {
    uint32_t last = UINT32_MAX;
    /* Lists are told by their stream, or by their channels where all is in one stream. */
    const uint32_t lists_before = (j->count == 1U) ? j->listed : 0U;
    if (j->listed > 0U) {
        last = (j->count == 1U) ? tit_add_question(tree, TIT_CHANNEL, (int32_t)j->listed - 1)
                                : tit_add_question(tree, TIT_STREAM, 0);
        const uint32_t leaf = tit_add_leaf(tree, TIT_PREDICT_LEFT, j->step, VALUES_CONTEXT);
        tree->nodes[last].data.question.below = (uint16_t)leaf;
    }
    for (uint32_t c = 0; c < j->channels; ++c) {
        if (c + 1U < j->channels) { /* later channels are asked for first */
            const uint32_t question = tit_add_question(tree, TIT_CHANNEL, (int32_t)(lists_before + c));
            if (last != UINT32_MAX) {
                tree->nodes[last].data.question.above = (uint16_t)question;
            }
            last = question;
        }
        const int32_t most = (int32_t)highest_level(counts, c);
        const uint32_t part = add_errors(j, tree, c, -most, most);
        if (c + 1U < j->channels) {
            tree->nodes[last].data.question.below = (uint16_t)part;
        } else if (last != UINT32_MAX) {
            tree->nodes[last].data.question.above = (uint16_t)part;
        }
    }
}

/* Where some groups were not looked at, every number needs a place in the codes, and every level in the tree. */
static void expect_all(const photo_job *j, tit_counts *counts) {
    const uint32_t range = (uint32_t)j->photo->deep->most * 8U; /* beyond any number */
    const uint32_t tokens = tit_tokenize(number_config, range).token + 1U;
    for (uint32_t c = 0; c < j->channels * LEVELS; ++c) {
        for (uint32_t t = 0; t < tokens; ++t) {
            counts->of[c][t] += 1U;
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

/* The tree and the codes, and in a picture of several groups the header of an empty stream behind them. */
static bool put_shared(photo_job *j, tit_pool *pool, tit_counts *counts, tit_bits *out) {
    const uint32_t contexts = CONTEXTS;
    tit_symbols lists = {.counts = counts};
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_tree *tree = tit_new(sizeof *tree);
    uint8_t *map = tit_new(TIT_TREE_LEAVES);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && tree != NULL && map != NULL && tit_bits_reserve(out, 64U) && push_lists(j, &lists) &&
              tit_group_contexts(&j->codes, counts, contexts, false);
    if (ok) {
        tree->count = 0;
        grow_tree(j, counts, tree);
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, tree, map, &leaves, scratch);
    }
    if (ok) {
        for (uint32_t i = 0; i < leaves; ++i) {
            map[i] = j->codes.map[map[i]];
        }
        const tit_stream_kind kind = {.map = map, .contexts = leaves, .config = number_config};
        ok = tit_put_codes(out, pool, &j->codes, counts, contexts, &kind, scratch) && tit_bits_reserve(out, 64U);
    }
    if (ok && j->count > 1U) {
        put_header(j, out, NO_TRANSFORM, true);
        ok = tit_put_symbols(out, &j->codes, &lists); /* some readers want the state even of a stream without any */
        tit_align(out);
    } else if (ok) {
        put_header(j, out, j->kinds[0], true);
        ok = put_before(&lists, &j->kept[0]);
    }
    tit_drop(lists.items);
    tit_drop(map);
    tit_drop(tree);
    tit_drop(scratch);
    return ok;
}

static void close_workers(photo_job *j) {
    for (uint32_t i = 0; j->workers != NULL && i < j->threads; ++i) {
        photo_worker *w = &j->workers[i];
        tit_drop(w->loaded[0]);
        tit_drop(w->counts);
        tit_drop(w->seen[0]);
        for (uint32_t k = 0; k < TIT_STREAMS_AT_ONCE; ++k) {
            tit_drop(w->symbols[k].items);
        }
        for (uint32_t k = 0; k < 2U; ++k) {
            tit_drop(w->weighted.sizes[k]);
            tit_drop(w->weighted.errors[k]);
        }
    }
    tit_drop(j->workers);
}

/* Sums up what all threads counted, in the counts of one of them. */
static tit_counts *sum_counts(const photo_job *j) {
    tit_counts *sum = NULL;
    for (uint32_t i = 0; i < j->threads; ++i) {
        if (j->workers[i].is_open && sum == NULL) {
            sum = j->workers[i].counts;
        } else if (j->workers[i].is_open) {
            tit_add_counts(sum, j->workers[i].counts, CONTEXTS);
        }
    }
    return sum;
}

static bool code_groups(photo_job *j, tit_pool *pool, tit_bits *shared) {
    if (j->photo->deep->most > UINT8_MAX) {
        tit_pool_run(pool, j->count, note_values, j);
        if (atomic_load(&j->failed) || !make_list(j, 0U, &j->lists[0]) ||
            (j->photo->frame.has_alpha && !make_list(j, ALPHA_LIST, &j->lists[ALPHA_LIST]))) {
            return false;
        }
        j->listed = count_listed(j);
        j->step = j->lists[(j->lists[0].values != NULL) ? 0U : (uint32_t)ALPHA_LIST].step;
    }
    tit_pool_run(pool, j->probes, probe_group, j);
    if (atomic_load(&j->failed)) {
        return false;
    }
    tit_counts *counts = sum_counts(j);
    if (j->probes < j->count) {
        expect_all(j, counts);
    }
    if (!put_shared(j, pool, counts, shared)) {
        return false;
    }
    tit_pool_run(pool, (j->count + TIT_STREAMS_AT_ONCE - 1U) / TIT_STREAMS_AT_ONCE, write_groups, j);
    return !atomic_load(&j->failed);
}

bool tit_add_deep_photo(tit_file *file, tit_pool *pool, const tit_deep_photo *photo) {
    tit_frame frame = photo->frame;
    frame.group_dim = GROUP;
    photo_job j = {
        .photo = photo,
        .channels = tit_frame_channels(&frame),
        .columns = (frame.width + GROUP - 1U) / GROUP,
        .count = tit_frame_group_count(&frame),
        .threads = tit_pool_threads(pool),
        .weights = {.up_share = 16, .left_share = 10, .mixed_shares = {7, 7, 7, 0, 0}, .most = {13U, 12U, 12U, 12U}},
    };
    const uint32_t probes = PROBED_GROUPS + j.count / PROBED_SHARE;
    j.probes = (probes < j.count) ? probes : j.count;
    set_limits(&j);
    j.workers = tit_new_zeroed(j.threads, sizeof *j.workers);
    j.groups = tit_new_zeroed(j.count, sizeof *j.groups);
    j.kept = tit_new_zeroed(j.count, sizeof *j.kept);
    j.kinds = tit_new_zeroed(j.count, sizeof *j.kinds);
    tit_section *sections = tit_new(j.count * sizeof *sections);
    tit_bits shared = {0};
    bool ok = j.workers != NULL && j.groups != NULL && j.kept != NULL && j.kinds != NULL && sections != NULL &&
              code_groups(&j, pool, &shared);
    close_workers(&j);
    tit_free_codes(&j.codes);
    for (uint32_t i = 0; i < LISTS; ++i) {
        tit_drop(j.lists[i].values);
        tit_drop(j.lists[i].places);
    }
    tit_drop(j.kinds);
    tit_drop(j.kept);
    if (ok && j.count == 1U) {
        ok = tit_put_bits(&shared, &j.groups[0]);
        tit_align(&shared);
    }
    if (!ok) {
        return false;
    }
    for (uint32_t i = 0; i < j.count; ++i) {
        sections[i] = (tit_section){j.groups[i].data, j.groups[i].len};
    }
    if (j.count == 1U) {
        sections[0] = (tit_section){shared.data, shared.len};
    }
    frame.shared = (tit_section){shared.data, shared.len};
    frame.groups = sections;
    return tit_add_frame(file, &frame);
}
