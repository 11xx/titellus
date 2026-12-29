#include "photo_deep.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "deep_group.h"
#include "memory.h"
#include "photo_sloped.h"
#include "read_weighted.h"

enum {
    GROUP = TIT_DEEP_GROUP,
    STRIDE = TIT_DEEP_STRIDE,
    CHANNELS = TIT_DEEP_CHANNELS,
    WEIGHTED_PIXELS = 1 << 18, /* larger pictures are coded by their slopes, which is quick */
    LEVELS = 38, /* of the largest error nearby: two for each time that it doubles, up to what trees can ask for */
    VALUES_CONTEXT = CHANNELS * LEVELS, /* of the lists of values */
    CONTEXTS,
    PROBED_GROUPS = 32, /* at least, whose numbers the codes are made for */
    PROBED_SHARE = 8, /* and one in so many of the others */
};

static const tit_uint_config number_config = {.split = 4, .msb = 2, .lsb = 0};

typedef struct photo_worker {
    tit_deep_samples samples;
    tit_symbols symbols[TIT_STREAMS_AT_ONCE];
    tit_counts *counts;
    tit_weighted weighted;
    bool is_open;
} photo_worker;

/* Writes each sample as its difference from the weighted guess. */
typedef struct photo_job {
    const tit_deep_groups *g;
    uint32_t probes;
    uint32_t threads;
    photo_worker *workers;
    tit_weights weights;
    int32_t limits[LEVELS - 1]; /* an error is on the level that says how many of these it is greater than */
    tit_symbols *kept; /* of the groups that were probed */
    uint8_t *transforms; /* and theirs */
    tit_codes codes;
    tit_bits *groups;
    _Atomic bool failed;
} photo_job;

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static photo_worker *open_worker(photo_job *j, uint32_t worker) {
    photo_worker *w = &j->workers[worker];
    if (w->is_open) {
        return w;
    }
    w->counts = tit_new_zeroed(1U, sizeof *w->counts);
    bool ok = tit_deep_open_samples(&w->samples) && w->counts != NULL;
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

/* Reads a group and transforms it, but for grey. Gives the transform. */
static uint32_t load_group(const photo_job *j, const photo_worker *w, const tit_extent *e) {
    enum { STEP = 8 }; /* one in so many rows chooses the transform */
    tit_transform_costs costs = {0};
    tit_deep_load_rows(j->g, &w->samples, e, 0U, e->height);
    if (j->g->photo->frame.is_grey) {
        return TIT_NO_TRANSFORM;
    }
    tit_deep_weigh(&w->samples, e->width, STEP / 2U, e->height, STEP, &costs);
    const uint32_t transform = tit_deep_cheaper(&costs);
    tit_deep_transform(&w->samples, e->width, 0U, e->height, transform);
    return transform;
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
static void push_channel(const photo_job *j, photo_worker *w, const tit_extent *e, uint32_t channel,
                         tit_symbols *symbols) {
    const int32_t *samples = tit_deep_channel(j->g, &w->samples, channel);
    tit_weighted *guess = &w->weighted;
    guess->width = e->width;
    for (uint32_t i = 0; i < 2U; ++i) {
        memset(guess->sizes[i], 0, e->width * sizeof *guess->sizes[i]);
        memset(guess->errors[i], 0, e->width * sizeof *guess->errors[i]);
    }
    const uint32_t width = e->width;
    for (uint32_t y = 0; y < e->height; ++y) {
        const int32_t *here = samples + (size_t)y * STRIDE;
        const int32_t *up = (y > 0U) ? here - STRIDE : NULL;
        const int32_t *up_up = (y > 1U) ? up - STRIDE : up;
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

/* Makes symbols of a group, whose transform is chosen here. */
static bool number_group(const photo_job *j, photo_worker *w, uint32_t index, tit_symbols *symbols) {
    const tit_extent e = tit_deep_extent(j->g, index);
    symbols->count = 0;
    symbols->counts = w->counts;
    if (!tit_symbols_reserve(symbols, (size_t)e.width * e.height * j->g->channels)) {
        return false;
    }
    j->transforms[index] = (uint8_t)load_group(j, w, &e);
    for (uint32_t c = 0; c < j->g->channels; ++c) {
        push_channel(j, w, &e, c, symbols);
    }
    return true;
}

static void probe_group(void *context, uint32_t worker, uint32_t index) {
    photo_job *j = context;
    photo_worker *w = open_worker(j, worker);
    const uint32_t group = (uint32_t)((uint64_t)index * j->g->count / j->probes);
    if (w != NULL && !number_group(j, w, group, &j->kept[group])) {
        atomic_store(&j->failed, true);
    }
}

static void write_groups(void *context, uint32_t worker, uint32_t index) {
    photo_job *j = context;
    photo_worker *w = open_worker(j, worker);
    const uint32_t first = index * TIT_STREAMS_AT_ONCE;
    const uint32_t count = (j->g->count - first < TIT_STREAMS_AT_ONCE) ? j->g->count - first : TIT_STREAMS_AT_ONCE;
    tit_bits *out[TIT_STREAMS_AT_ONCE] = {NULL};
    const tit_symbols *symbols[TIT_STREAMS_AT_ONCE] = {NULL};
    bool ok = w != NULL && !atomic_load(&j->failed);
    for (uint32_t i = 0; ok && i < count; ++i) {
        const uint32_t group = first + i;
        out[i] = &j->groups[group];
        symbols[i] = &j->kept[group];
        if (symbols[i]->items == NULL) {
            symbols[i] = &w->symbols[i];
            ok = number_group(j, w, group, &w->symbols[i]);
        }
        ok = ok && tit_bits_reserve(out[i], 64U);
        if (ok && j->g->count > 1U) { /* that of a lone group stands before its lists */
            tit_deep_put_header(j->g, out[i], j->transforms[group]);
        }
    }
    if (!ok || !tit_put_streams(out, &j->codes, symbols, count)) {
        atomic_store(&j->failed, true);
        return;
    }
    for (uint32_t i = 0; j->g->count > 1U && i < count; ++i) { /* a lone group goes on where the codes end */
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

/* What the tree of a channel is made for. */
typedef struct grower {
    const photo_job *job;
    const tit_counts *counts;
} grower;

static uint32_t add_channel(void *context, tit_tree *tree, uint32_t channel) {
    const grower *g = context;
    const int32_t most = (int32_t)highest_level(g->counts, channel);
    return add_errors(g->job, tree, channel, -most, most);
}

/* Where some groups were not looked at, every number needs a place in the codes, and every level in the tree. */
static void expect_all(const photo_job *j, tit_counts *counts) {
    const uint32_t tokens = tit_deep_tokens(j->g);
    for (uint32_t c = 0; c < j->g->channels * LEVELS; ++c) {
        for (uint32_t t = 0; t < tokens; ++t) {
            counts->of[c][t] += 1U;
        }
    }
}

static void close_workers(photo_job *j) {
    for (uint32_t i = 0; j->workers != NULL && i < j->threads; ++i) {
        photo_worker *w = &j->workers[i];
        tit_drop(w->samples.memory);
        tit_drop(w->counts);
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

/* Makes the symbols of some groups, or of all, and gives their counts. */
static tit_counts *probe_groups(photo_job *j, tit_pool *pool) {
    tit_pool_run(pool, j->probes, probe_group, j);
    if (atomic_load(&j->failed)) {
        return NULL;
    }
    tit_counts *counts = sum_counts(j);
    if (j->probes < j->g->count) {
        expect_all(j, counts);
    }
    return counts;
}

static bool code_groups(photo_job *j, tit_pool *pool, tit_bits *shared) {
    tit_counts *counts = probe_groups(j, pool);
    if (counts == NULL) {
        return false;
    }
    grower grow = {.job = j, .counts = counts};
    const tit_deep_shared s = {
        .counts = counts,
        .contexts = CONTEXTS,
        .codes = &j->codes,
        .add_channel = add_channel,
        .context = &grow,
        .lone = (j->g->count == 1U) ? &j->kept[0] : NULL,
        .transform = j->transforms[0],
    };
    if (!tit_deep_put_shared(j->g, pool, &s, shared)) {
        return false;
    }
    tit_pool_run(pool, (j->g->count + TIT_STREAMS_AT_ONCE - 1U) / TIT_STREAMS_AT_ONCE, write_groups, j);
    return !atomic_load(&j->failed);
}

/* Codes the groups, and what they share. False when memory runs out. */
static bool code_weighted(const tit_deep_groups *g, tit_pool *pool, tit_bits *shared, tit_bits *groups) {
    const uint32_t probes = PROBED_GROUPS + g->count / PROBED_SHARE;
    photo_job j = {
        .g = g,
        .threads = tit_pool_threads(pool),
        .probes = (probes < g->count) ? probes : g->count,
        .weights = {.up_share = 16, .left_share = 10, .mixed_shares = {7, 7, 7, 0, 0}, .most = {13U, 12U, 12U, 12U}},
        .groups = groups,
    };
    set_limits(&j);
    j.workers = tit_new_zeroed(j.threads, sizeof *j.workers);
    j.kept = tit_new_zeroed(g->count, sizeof *j.kept);
    j.transforms = tit_new_zeroed(g->count, sizeof *j.transforms);
    const bool ok = j.workers != NULL && j.kept != NULL && j.transforms != NULL && code_groups(&j, pool, shared);
    close_workers(&j);
    tit_free_codes(&j.codes);
    tit_drop(j.transforms);
    tit_drop(j.kept);
    return ok;
}

bool tit_add_deep_photo(tit_file *file, tit_pool *pool, const tit_deep_photo *photo) {
    tit_deep_photo sized = *photo;
    sized.frame.group_dim = GROUP;
    tit_frame *frame = &sized.frame;
    tit_deep_groups g = tit_deep_groups_of(&sized);
    const bool is_large = (uint64_t)frame->width * frame->height > WEIGHTED_PIXELS;
    tit_bits *groups = tit_new_zeroed(g.count, sizeof *groups);
    tit_section *sections = tit_new(g.count * sizeof *sections);
    tit_bits shared = {0};
    bool ok = groups != NULL && sections != NULL &&
              (photo->deep->most <= UINT8_MAX || tit_deep_list_values(&g, pool, is_large)) &&
              (is_large ? tit_code_sloped(&g, pool, &shared, groups) : code_weighted(&g, pool, &shared, groups));
    tit_deep_drop_lists(&g);
    if (ok && g.count == 1U) {
        ok = tit_put_bits(&shared, &groups[0]);
        tit_align(&shared);
    }
    if (!ok) {
        return false;
    }
    for (uint32_t i = 0; i < g.count; ++i) {
        sections[i] = (tit_section){groups[i].data, groups[i].len};
    }
    if (g.count == 1U) {
        sections[0] = (tit_section){shared.data, shared.len};
    }
    frame->shared = (tit_section){shared.data, shared.len};
    frame->groups = sections;
    return tit_add_frame(file, frame);
}
