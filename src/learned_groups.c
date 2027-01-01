#include "learned_groups.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#include "colour_transform.h"
#include "learned_codes.h"
#include "learned_walk.h"
#include "memory.h"

enum {
    WIDEST = 256, /* group */
    MOST_PIXELS = 1 << 22, /* each channel of which takes eleven bytes while it is written */
    CHANNELS = TIT_LEARNED_PARTS,
    HEADER_BYTES = 32,
    PRICED_PAIRS = 8, /* of rows, to choose the transform */
    STRETCH = 16, /* samples taken side by side: one place says more than its neighbours */
    AROUND = 2, /* rows above a stretch, and samples beside it, that are looked at for it */
    WINDOW = STRETCH + 2 * AROUND,
    STRETCHES_AT_ONCE = 64,
    MOST_SAMPLES = 1 << 16, /* of each channel, but for the last stretch; otherwise half of the pixels, */
    LEAST_SAMPLES = 1 << 12, /* or so many */
};

static const float least_repeated = 0.55F; /* of the pixels: in photographs about a fifth is */

/* The questions that may be asked: how the surroundings slope, and what the gradient says. Others hardly save bytes. */
static const uint32_t asked = 1U << TIT_GRADIENT | 1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE |
                              1U << TIT_UPPER_SLOPE | 1U << TIT_OUTER_SLOPE;
/* What the channel before is, and how far the gradient misses it. */
static const uint32_t asked_before = 1U << (TIT_BEFORE + 1) | 1U << (TIT_BEFORE + 2);

/* What a thread needs for itself. */
typedef struct learned_worker {
    tit_learned_look *look;
    tit_learned_walk *walks[CHANNELS];
    int16_t *samples; /* of a group, channel by channel */
    tit_kind_counts *counts; /* for each leaf */
} learned_worker;

/* A part of the picture that is coded by itself. */
typedef struct window {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} window;

typedef struct groups_job {
    const tit_pixels *pixels;
    uint32_t group_dim;
    uint32_t channels;
    uint32_t across; /* groups in a row of them */
    uint32_t count;
    uint32_t threads;
    learned_worker *workers;
    uint32_t type; /* of the transform */
    uint32_t stretches;
    uint64_t step; /* pixels from the part of one stretch to that of the next */
    tit_learned_samples samples[CHANNELS];
    tit_learned_tree *tree;
    uint8_t *leaves; /* of all samples, group by group and channel by channel, */
    uint16_t *numbers; /* and what is written of them */
    tit_learned_codes *codes;
    tit_symbols *symbols; /* of each group */
    tit_photo *photo;
    bool plain; /* without vector instructions */
    _Atomic bool failed;
} groups_job;

static window group_at(const groups_job *job, uint32_t index) {
    const uint32_t dim = job->group_dim;
    const uint32_t x = index % job->across * dim;
    const uint32_t y = index / job->across * dim;
    const uint32_t right = job->pixels->width - x;
    const uint32_t below = job->pixels->height - y;
    return (window){x, y, (right < dim) ? right : dim, (below < dim) ? below : dim};
}

/* Where the samples of a group begin among all. */
static size_t place_of(const groups_job *job, const window *w) {
    return ((size_t)w->y * job->pixels->width + (size_t)w->x * w->height) * job->channels;
}

/* The memory of a worker for pixels. Null when there is none. */
static learned_worker *open_worker(groups_job *job, uint32_t worker) {
    learned_worker *w = &job->workers[worker];
    if (w->samples == NULL) {
        w->samples = tit_new((size_t)WIDEST * WIDEST * CHANNELS * sizeof *w->samples);
    }
    if (w->samples == NULL) {
        atomic_store(&job->failed, true);
        return NULL;
    }
    return w;
}

static void load_planes(const groups_job *job, const learned_worker *w, const window *from,
                        tit_learned_plane planes[CHANNELS]) {
    const size_t area = (size_t)from->width * from->height;
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        planes[c] = (tit_learned_plane){
            .samples = w->samples + c * area,
            .width = from->width,
            .height = from->height,
            .channel = c,
            .has_before = c > 0U,
        };
    }
    for (uint32_t y = 0; y < from->height; ++y) {
        int16_t *const first = w->samples + (size_t)y * from->width;
        int16_t *const to[3] = {first, first + area, first + 2U * area};
        tit_transform_colours(job->pixels->cells[from->y + y] + from->x, from->width, job->type, true, to);
    }
    if (job->channels == CHANNELS) {
        memset(w->samples + 3U * area, 0, area * sizeof *w->samples); /* the alpha of cells */
    }
}

/* Whether enough pixels of the lower rows of pairs are what stands left of them or above. */
static bool is_repeated(const uint32_t *pixels, uint32_t width, uint32_t pairs) {
    size_t equal = 0;
    for (uint32_t i = 0; i < pairs; ++i) {
        const uint32_t *above = pixels + (size_t)i * 2U * width;
        const uint32_t *row = above + width;
        for (uint32_t x = 1; x < width; ++x) {
            equal += row[x] == row[x - 1U] || row[x] == above[x];
        }
    }
    return (float)equal >= least_repeated * (float)((size_t)pairs * (width - 1U));
}

/*
 * Looks at some rows of the picture: whether it suits, and which transform does. All groups have the same one, so
 * that the tree knows what it asks about.
 */
static bool look_over(groups_job *job, bool *suits) {
    const tit_pixels *v = job->pixels;
    const uint32_t pairs = (v->height / 2U < PRICED_PAIRS) ? v->height / 2U : PRICED_PAIRS;
    const size_t count = (size_t)v->width * pairs * 2U;
    uint32_t *pixels = tit_new(count * sizeof *pixels);
    int16_t *samples = tit_new(count * 3U * sizeof *samples);
    const bool ok = pixels != NULL && samples != NULL;
    for (uint32_t i = 0; ok && i < pairs; ++i) {
        const uint32_t y = (uint32_t)(((uint64_t)i * 2U + 1U) * v->height / (2U * pairs)) - 1U;
        memcpy(pixels + (size_t)i * 2U * v->width, v->cells[y], v->width * sizeof *pixels);
        memcpy(pixels + ((size_t)i * 2U + 1U) * v->width, v->cells[y + 1U], v->width * sizeof *pixels);
    }
    if (ok) {
        int16_t *const planes[3] = {samples, samples + count, samples + 2U * count};
        *suits = is_repeated(pixels, v->width, pairs);
        job->type = *suits ? tit_choose_transform(pixels, v->width, pairs * 2U, 2U, true, planes) : 0U;
    }
    tit_drop(pixels);
    tit_drop(samples);
    return ok;
}

/* Takes samples from a stretch that lies somewhere in its part of all pixels. */
static void take_stretch(groups_job *job, learned_worker *w, uint32_t index) {
    const uint32_t dim = job->group_dim;
    const uint32_t width = job->pixels->width;
    const uint64_t random = (index + 1U) * 0x9E3779B1U >> 16U;
    const uint64_t at = index * job->step + (random * job->step >> 16U);
    const uint32_t row = (uint32_t)(at / width);
    uint32_t x = (uint32_t)(at % width);
    x = (x / dim * dim + STRETCH > width) ? width / dim * dim - STRETCH : x;
    const window g = group_at(job, row / dim * job->across + x / dim);
    x = (x + STRETCH <= g.x + g.width) ? x : g.x + g.width - STRETCH;
    const uint32_t left = (x >= g.x + AROUND) ? x - AROUND : g.x;
    const uint32_t top = (row >= g.y + AROUND) ? row - AROUND : g.y;
    const uint32_t right = (x + STRETCH < g.x + g.width) ? x + STRETCH + 1U : x + STRETCH;
    const window around = {.x = left, .y = top, .width = right - left, .height = row + 1U - top};
    tit_learned_plane planes[CHANNELS];
    load_planes(job, w, &around, planes);
    for (uint32_t c = 0; c < job->channels; ++c) {
        const tit_learned_stretch stretch = {.plane = &planes[c], .y = row - top, .x = x - left, .count = STRETCH};
        tit_learned_take(&job->samples[c], w->look, &stretch, index * STRETCH);
    }
}

static void take_samples(void *context, uint32_t worker, uint32_t part) {
    groups_job *job = context;
    learned_worker *w = open_worker(job, worker);
    if (w != NULL && w->look == NULL) {
        w->look = tit_learned_open_look(WINDOW, asked | asked_before, (1U << TIT_LEARNED_PREDICTORS) - 1U);
    }
    if (w == NULL || w->look == NULL) {
        atomic_store(&job->failed, true);
        return;
    }
    const uint32_t first = part * STRETCHES_AT_ONCE;
    for (uint32_t i = first; i < first + STRETCHES_AT_ONCE && i < job->stretches; ++i) {
        take_stretch(job, w, i);
    }
}

static void cut_samples(void *context, uint32_t worker, uint32_t channel) {
    groups_job *job = context;
    (void)worker;
    if (!tit_learned_cut(&job->samples[channel])) {
        atomic_store(&job->failed, true);
    }
}

/* Grows the tree from stretches of all parts of the picture. */
static bool learn(groups_job *job, tit_pool *pool) {
    const uint64_t pixels = (uint64_t)job->pixels->width * job->pixels->height;
    const uint64_t few = (pixels < LEAST_SAMPLES) ? pixels : LEAST_SAMPLES;
    const uint64_t part = (pixels / 2U < few) ? few : pixels / 2U;
    const uint32_t most = MOST_SAMPLES / STRETCH - 1U;
    job->stretches = (part / STRETCH < most) ? (uint32_t)(part / STRETCH) : most;
    job->step = pixels / job->stretches;
    bool ok = true;
    for (uint32_t c = 0; c < job->channels; ++c) {
        const uint32_t properties = asked | ((c > 0U) ? asked_before : 0U);
        ok = tit_learned_open(&job->samples[c], job->stretches * STRETCH, pixels, properties, job->plain) && ok;
    }
    if (!ok) {
        return false;
    }
    tit_pool_run(pool, (job->stretches + STRETCHES_AT_ONCE - 1U) / STRETCHES_AT_ONCE, take_samples, job);
    tit_pool_run(pool, job->channels, cut_samples, job);
    if (atomic_load(&job->failed)) {
        return false;
    }
    job->tree = tit_learned_grow(job->samples, job->channels, TIT_ALL_LEAVES, pool);
    return job->tree != NULL;
}

/* Finds leaves and numbers of a group, and counts them. */
/* Opens what a thread needs to number groups. What an earlier try found no memory for may still be missing. */
static bool open_walks(const groups_job *job, learned_worker *w) {
    if (w->counts == NULL) {
        w->counts = tit_new_zeroed(job->tree->leaves, sizeof *w->counts);
    }
    bool ok = w->counts != NULL;
    for (uint32_t c = 0; ok && c < job->channels; ++c) {
        if (w->walks[c] == NULL) {
            w->walks[c] = tit_learned_open_walk(&job->tree->tree, job->tree->roots[c], WIDEST, job->plain);
        }
        ok = w->walks[c] != NULL;
    }
    return ok;
}

static void number_group(void *context, uint32_t worker, uint32_t index) {
    groups_job *job = context;
    learned_worker *w = open_worker(job, worker);
    if (w == NULL || !open_walks(job, w)) {
        atomic_store(&job->failed, true);
        return;
    }
    const window g = group_at(job, index);
    const size_t area = (size_t)g.width * g.height;
    tit_learned_plane planes[CHANNELS];
    load_planes(job, w, &g, planes);
    for (uint32_t c = 0; c < job->channels; ++c) {
        uint8_t *leaves = job->leaves + place_of(job, &g) + c * area;
        uint16_t *numbers = job->numbers + place_of(job, &g) + c * area;
        tit_learned_walk_plane(w->walks[c], &planes[c], leaves, numbers);
        tit_kind_counts *counts = w->counts + job->tree->first[c];
        for (size_t i = 0; i < area; ++i) {
            counts[leaves[i]][tit_number_kind(numbers[i])] += 1U;
        }
    }
}

static bool make_codes(groups_job *job) {
    tit_kind_counts *sums = tit_new_zeroed(job->tree->leaves, sizeof *sums);
    for (uint32_t i = 0; sums != NULL && i < job->threads; ++i) {
        tit_kind_counts *counts = job->workers[i].counts;
        for (uint32_t leaf = 0; counts != NULL && leaf < job->tree->leaves; ++leaf) {
            for (uint32_t kind = 0; kind < TIT_NUMBER_KINDS; ++kind) {
                sums[leaf][kind] += counts[leaf][kind];
            }
        }
    }
    const bool ok = sums != NULL && tit_learned_make_codes(job->codes, sums, job->tree->leaves);
    tit_drop(sums);
    return ok;
}

static void put_group_header(tit_bits *out, uint32_t type) {
    static const tit_u32 type_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    tit_put(out, 1U | 1U << 1U | 1U << 2U, 4U); /* the shared tree, default weights, one transform */
    tit_put(out, 0U, 2U + 5U); /* of colours, from the first channel */
    tit_put_u32(out, &type_field, type);
}

static void list_group(void *context, uint32_t worker, uint32_t index) {
    groups_job *job = context;
    tit_symbols *s = &job->symbols[index];
    tit_bits *out = &job->photo->group_bits[index];
    const window g = group_at(job, index);
    const size_t place = place_of(job, &g);
    (void)worker;
    s->count = (size_t)g.width * g.height * job->channels;
    if (!tit_symbols_reserve(s, s->count) || !tit_bits_reserve(out, HEADER_BYTES)) {
        atomic_store(&job->failed, true);
        return;
    }
    const size_t area = (size_t)g.width * g.height;
    for (uint32_t c = 0; c < job->channels; ++c) {
        const size_t at = place + c * area;
        tit_learned_list_symbols(job->codes, job->tree->first[c], job->leaves + at, job->numbers + at, area,
                                 s->items + c * area);
    }
    put_group_header(out, job->type);
}

/* Writes all groups in the codes. */
static bool put_groups(groups_job *job, tit_pool *pool) {
    tit_pool_run(pool, job->count, list_group, job);
    tit_bits **out = tit_new(job->count * sizeof(tit_bits *));
    const tit_symbols **symbols = tit_new(job->count * sizeof(tit_symbols *));
    bool ok = !atomic_load(&job->failed) && out != NULL && symbols != NULL;
    for (uint32_t i = 0; ok && i < job->count; ++i) {
        out[i] = &job->photo->group_bits[i];
        symbols[i] = &job->symbols[i];
    }
    ok = ok && tit_put_all_streams(pool, out, &job->codes->codes, symbols, job->count);
    for (uint32_t i = 0; ok && i < job->count; ++i) {
        tit_align(out[i]);
    }
    tit_drop(out);
    tit_drop((void *)symbols);
    return ok;
}

static bool run_job(groups_job *job, tit_pool *pool, bool *fits) {
    if (!look_over(job, fits)) {
        return false;
    }
    if (!*fits) {
        return true;
    }
    if (!learn(job, pool)) {
        return false;
    }
    const size_t samples = (size_t)job->pixels->width * job->pixels->height * job->channels;
    job->leaves = tit_new(samples);
    job->numbers = tit_new(samples * sizeof *job->numbers);
    if (job->leaves == NULL || job->numbers == NULL) {
        return false;
    }
    tit_pool_run(pool, job->count, number_group, job);
    const bool is_alone = job->count == 1U; /* what would be shared then stands in front of the only group */
    tit_bits *shared = is_alone ? &job->photo->group_bits[0] : &job->photo->shared_bits;
    if (atomic_load(&job->failed) || !make_codes(job) ||
        !tit_learned_put_front(shared, pool, job->tree, job->channels, job->codes) ||
        !tit_bits_reserve(shared, HEADER_BYTES)) {
        return false;
    }
    if (!is_alone) {
        tit_put(shared, 3U, 4U); /* the shared tree, usual constants, no transforms */
        tit_put(shared, TIT_ANS_INITIAL, 32U); /* some readers want the state even of a stream without samples */
        tit_align(shared);
    }
    return put_groups(job, pool);
}

static void close_job(groups_job *job) {
    for (uint32_t i = 0; job->workers != NULL && i < job->threads; ++i) {
        learned_worker *w = &job->workers[i];
        tit_learned_close_look(w->look);
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            tit_learned_close_walk(w->walks[c]);
        }
        tit_drop(w->samples);
        tit_drop(w->counts);
    }
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        tit_learned_close(&job->samples[c]);
    }
    for (uint32_t i = 0; i < job->count; ++i) {
        if (job->symbols != NULL) {
            tit_drop(job->symbols[i].items);
        }
    }
    tit_learned_tree_close(job->tree);
    tit_learned_free_codes(job->codes);
    tit_drop(job->workers);
    tit_drop(job->leaves);
    tit_drop(job->numbers);
    tit_drop(job->codes);
    tit_drop(job->symbols);
}

static bool code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim, bool plain,
                 bool *fits) {
    const uint32_t across = (pixels->width + group_dim - 1U) / group_dim;
    groups_job job = {
        .pixels = pixels,
        .group_dim = group_dim,
        .channels = pixels->has_alpha ? 4U : 3U,
        .across = across,
        .count = across * ((pixels->height + group_dim - 1U) / group_dim),
        .threads = tit_pool_threads(pool),
        .photo = photo,
        .plain = plain,
    };
    assert(group_dim <= WIDEST && pixels->cells != NULL);
    *fits = false;
    if (pixels->width < STRETCH || pixels->height < 2U || (uint64_t)pixels->width * pixels->height > MOST_PIXELS) {
        return true;
    }
    *photo = (tit_photo){.group_count = job.count};
    photo->groups = tit_new_zeroed(job.count, sizeof *photo->groups);
    photo->group_bits = tit_new_zeroed(job.count, sizeof *photo->group_bits);
    job.workers = tit_new_zeroed(job.threads, sizeof *job.workers);
    job.codes = tit_new_zeroed(1U, sizeof *job.codes);
    job.symbols = tit_new_zeroed(job.count, sizeof *job.symbols);
    const bool ok = photo->groups != NULL && photo->group_bits != NULL && job.workers != NULL && job.codes != NULL &&
                    job.symbols != NULL && run_job(&job, pool, fits);
    close_job(&job);
    if (!ok || !*fits) {
        *fits = false;
        tit_photo_release(photo);
        return ok;
    }
    photo->shared = (tit_section){.data = photo->shared_bits.data, .size = photo->shared_bits.len};
    for (uint32_t i = 0; i < photo->group_count; ++i) {
        photo->groups[i] = (tit_section){.data = photo->group_bits[i].data, .size = photo->group_bits[i].len};
    }
    return true;
}

bool tit_learned_groups_code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                             bool *fits) {
    return code(photo, pool, pixels, group_dim, false, fits);
}

bool tit_learned_groups_code_plainly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                     bool *fits) {
    return code(photo, pool, pixels, group_dim, true, fits);
}
