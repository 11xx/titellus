#include "photo_contexts.h"

#include <stdatomic.h>

#include "cpu.h"
#include "memory.h"
#include "photo_light.h"
#include "photo_plan.h"
#include "photo_rows.h"
#include "photo_stream.h"
#include "photo_ways.h"

enum {
    HEADER_BYTES = 32,
    /* Up to here all is predicted before the plan is made, and kept until it is written. */
    KEPT_PIXELS = 1 << 18,
    KEPT_SHEET_PIXELS = 1 << 20, /* whose parts are less alike */
    PROBED_PIXELS = 1 << 17,
    PROBED_SHEET_PIXELS = 1 << 18, /* enough to plan a larger picture */
    CODE_NUMBERS = 1 << 11, /* so many need a further code to start with */
    LEAST_CODES = 4,
    LIGHT_CODES = 16, /* at most, where nothing is weighed: more hardly save bytes, and fill the nearest cache */
    PARTS = 6, /* of a channel's counts, added up by different threads */
    SAMPLED_ROWS = 16, /* of a group, to choose its transform */
    PROBE_SHARE = 16, /* the least part of a group that is probed */
    SHEET_PROBE_SHARE = 8, /* and in a sheet, whose parts are less alike */
};

/* What a thread needs for itself. */
typedef struct photo_worker {
    tit_strip strip;
    tit_box_counts *counts; /* for each box of each channel */
    bool *too_large; /* and whether a number of the weighted guess did not fit there */
    tit_packed *numbers; /* of the groups whose streams are written at once */
    uint8_t *room;
    bool is_open;
} photo_worker;

/* What is known of a sample in one number, for pictures small enough to be kept whole: a cell and both numbers. */
typedef uint32_t seen_sample;

enum {
    SEEN_CELL = 2 * TIT_PHOTO_NUMBER_BITS,
};

typedef struct photo_job {
    const tit_pixels *pixels;
    uint32_t group_dim;
    bool is_light; /* all channels are, and only some rows are looked at before all are written */
    uint32_t columns;
    uint32_t count; /* of groups */
    uint32_t threads;
    uint32_t batch; /* groups that a thread writes at once */
    uint32_t probe_rows; /* that each group gives to the plan; all of them when samples are kept */
    size_t group_numbers; /* in the largest group */
    size_t boxes; /* of all channels */
    tit_plan_limits limits;
    photo_worker *workers;
    seen_sample *seen; /* group by group; null when only some rows are probed */
    tit_transform *transforms;
    _Atomic uint32_t parts_left[TIT_PHOTO_CHANNELS]; /* that are still to be added up */
    tit_channel_cuts cuts[TIT_PHOTO_CHANNELS];
    uint8_t token_of[TIT_PHOTO_NUMBERS]; /* with the finest config */
    uint16_t box_of[2][TIT_CHANNEL_CELLS]; /* where the counts of a cell stand in its channel, which may be light */
    tit_photo_plan plan;
    uint32_t packing[TIT_PHOTO_CELLS]; /* where a cell's guess stands, and above that its code in a packed number */
    tit_stream_codes *codes;
    tit_photo *photo;
    _Atomic bool failed; /* memory ran out */
    bool knows_too_large; /* the plan avoids all places where that happens */
    _Atomic bool too_large; /* somewhere a number does not fit its codes */
} photo_job;

static tit_photo_group group_at(const photo_job *job, uint32_t index) {
    tit_photo_group g = tit_photo_group_at(job->pixels, job->limits.channels, job->group_dim, index);
    g.transform = job->transforms[index];
    return g;
}

/* One of the bands of a group that are probed, spread over it and behind a row that only leads in. */
static tit_photo_group band_of(const photo_job *job, const tit_photo_group *g, uint32_t index, uint32_t band) {
    enum { STEP = 89 }; /* so that the bands of neighbours lie at different heights */
    const uint32_t bands = job->probe_rows / TIT_PHOTO_STRIP;
    tit_photo_group rows = *g;
    if (g->height > TIT_PHOTO_STRIP + 1U) {
        const uint32_t room = g->height - TIT_PHOTO_STRIP;
        rows.y += (index * STEP + band * room / bands) % room;
        rows.height = TIT_PHOTO_STRIP + 1U;
    }
    return rows;
}

static uint32_t most_of(uint32_t number) {
    return (number < TIT_PHOTO_NUMBERS) ? number : TIT_PHOTO_NUMBERS - 1U;
}

/* The counts of a channel, and how its cells lie among them. */
typedef struct channel_counts {
    tit_box_counts *of;
    const uint16_t *box_of;
} channel_counts;

static const uint16_t *boxes_of(const photo_job *job, uint32_t channel) {
    return job->box_of[job->limits.is_light[channel] ? 1 : 0];
}

static channel_counts counts_of(const photo_job *job, const photo_worker *w, uint32_t channel) {
    return (channel_counts){w->counts + (size_t)channel * job->limits.boxes, boxes_of(job, channel)};
}

static void count_sample(const photo_job *job, channel_counts counts, uint32_t cell, uint32_t weighted,
                         uint32_t gradient) {
    tit_token_counts *box = counts.of[counts.box_of[cell]].of;
    box[TIT_GUESS_WEIGHTED][job->token_of[weighted]] += 1U;
    box[TIT_GUESS_GRADIENT][job->token_of[gradient]] += 1U;
}

static void count_row(const photo_job *job, const tit_strip *s, uint32_t row, uint32_t width, channel_counts counts) {
    const size_t start = row * s->stride;
    for (size_t i = start; i < start + width; ++i) {
        const uint32_t weighted = most_of(tit_number(s->numbers[i], TIT_GUESS_WEIGHTED));
        count_sample(job, counts, s->cells[i], weighted, most_of(tit_number(s->numbers[i], TIT_GUESS_GRADIENT)));
    }
}

/* Joins what is known of each sample of a row. False when a number does not fit. */
static inline __attribute__((always_inline)) bool
join_row(const uint32_t *restrict numbers, const uint16_t *restrict cells, uint32_t width, seen_sample *restrict out) {
    uint32_t all = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t weighted = numbers[x] & 0xFFFFU;
        all |= weighted;
        out[x] = (weighted & (TIT_PHOTO_NUMBERS - 1U)) | numbers[x] >> 16U << TIT_PHOTO_NUMBER_BITS |
                 (uint32_t)cells[x] << SEEN_CELL;
    }
    return all < TIT_PHOTO_NUMBERS;
}

#if TIT_X86
TIT_AVX2 static bool join_row_fast(const uint32_t *numbers, const uint16_t *cells, uint32_t width, seen_sample *out) {
    return join_row(numbers, cells, width, out);
}
#endif

static bool keep_row(const tit_strip *s, uint32_t row, uint32_t width, seen_sample *out, bool plain) {
    const uint32_t *numbers = s->numbers + row * s->stride;
    const uint16_t *cells = s->cells + row * s->stride;
#if TIT_X86
    if (!plain) {
        return join_row_fast(numbers, cells, width, out);
    }
#endif
    (void)plain;
    return join_row(numbers, cells, width, out);
}

enum {
    RUN = 8, /* samples that are looked at together */
};

/* Whether a run of samples is nothing at all, as between the pictures of a sheet. */
static inline __attribute__((always_inline)) bool is_nothing(const seen_sample *seen) {
    uint64_t pairs[RUN / 2];
    memcpy(pairs, seen, sizeof pairs);
    return (pairs[0] | pairs[1] | pairs[2] | pairs[3]) == 0U;
}

static void count_seen(const photo_job *job, const seen_sample *seen, size_t count, channel_counts counts) {
    enum { MASK = TIT_PHOTO_NUMBERS - 1 };
    uint32_t nothing = 0;
    for (size_t i = 0; i < count;) {
        const size_t end = (count - i < RUN) ? count : i + RUN;
        if (end - i == RUN && is_nothing(seen + i)) {
            nothing += RUN;
            i = end;
            continue;
        }
        for (; i < end; ++i) {
            const seen_sample v = seen[i];
            count_sample(job, counts, v >> SEEN_CELL, v & MASK, v >> TIT_PHOTO_NUMBER_BITS & MASK);
        }
    }
    counts.of[0].of[TIT_GUESS_WEIGHTED][0] += nothing;
    counts.of[0].of[TIT_GUESS_GRADIENT][0] += nothing;
}

/* Next to extreme pixels the weighted guess can miss by more than any sample is worth. Such places are written down. */
static void note_too_large(photo_job *job, uint32_t worker, uint32_t channel, uint32_t row, uint32_t width) {
    const photo_worker *w = &job->workers[worker];
    const size_t start = row * w->strip.stride;
    bool *too_large = w->too_large + (size_t)channel * job->limits.boxes;
    const uint16_t *box_of = boxes_of(job, channel);
    for (size_t i = start; i < start + width; ++i) {
        if (tit_number(w->strip.numbers[i], TIT_GUESS_WEIGHTED) >= TIT_PHOTO_NUMBERS) {
            too_large[box_of[w->strip.cells[i]]] = true;
        }
    }
    atomic_store_explicit(&job->too_large, true, memory_order_relaxed);
}

/* Where a group's samples are kept, channel after channel. */
static seen_sample *seen_of(const photo_job *job, const tit_photo_group *g) {
    return job->seen + ((size_t)g->y * job->pixels->width + (size_t)g->x * g->height) * g->channels;
}

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static photo_worker *open_worker(photo_job *job, uint32_t worker) {
    photo_worker *w = &job->workers[worker];
    if (!w->is_open && !atomic_load_explicit(&job->failed, memory_order_relaxed)) {
        const uint32_t widest = (job->pixels->width < job->group_dim) ? job->pixels->width : job->group_dim;
        w->counts = tit_new_zeroed(job->boxes, sizeof *w->counts);
        w->too_large = tit_new_zeroed(job->boxes, sizeof *w->too_large);
        w->numbers = tit_new((job->seen == NULL) ? job->batch * job->group_numbers * sizeof *w->numbers : 1U);
        w->room = tit_new(job->batch * tit_stream_room(job->group_numbers));
        w->is_open = tit_strip_open(&w->strip, widest, job->limits.channels) && w->counts != NULL &&
                     w->too_large != NULL && w->numbers != NULL && w->room != NULL;
    }
    if (!w->is_open) {
        atomic_store(&job->failed, true);
        return NULL;
    }
    w->strip.is_sparse = job->pixels->cells != NULL;
    memcpy(w->strip.is_light, job->limits.is_light, sizeof w->strip.is_light);
    return w;
}

static void probe_group(photo_job *job, photo_worker *w, const tit_photo_group *g, uint32_t index) {
    const bool plain = job->limits.plain;
    tit_strip *s = &w->strip;
    for (uint32_t band = 0; band < job->probe_rows / TIT_PHOTO_STRIP; ++band) {
        const tit_photo_group rows = band_of(job, g, index, band);
        tit_strip_begin(s);
        while (tit_strip_next(s, &rows, plain)) {
            for (uint32_t c = 0; c < g->channels; ++c) {
                tit_strip_predict(s, &rows, c, plain);
                for (uint32_t row = 0; row < s->rows && (s->first != 0U || rows.y == g->y); ++row) {
                    count_row(job, s, row, g->width, counts_of(job, w, c));
                }
            }
        }
    }
}

/* Predicts all of a group, so that this is done when it comes to writing. */
static void keep_group(photo_job *job, uint32_t worker, const tit_photo_group *g) {
    const bool plain = job->limits.plain;
    photo_worker *w = &job->workers[worker];
    tit_strip *s = &w->strip;
    const size_t area = (size_t)g->width * g->height;
    seen_sample *seen = seen_of(job, g);
    tit_strip_begin(s);
    while (tit_strip_next(s, g, plain)) {
        for (uint32_t c = 0; c < g->channels; ++c) {
            seen_sample *out = seen + c * area + (size_t)s->first * g->width;
            tit_strip_predict(s, g, c, plain);
            for (uint32_t row = 0; row < s->rows; ++row) {
                if (!keep_row(s, row, g->width, out + (size_t)row * g->width, plain)) {
                    note_too_large(job, worker, c, row, g->width);
                }
            }
        }
    }
    for (uint32_t c = 0; c < g->channels; ++c) {
        count_seen(job, seen + c * area, area, counts_of(job, w, c));
    }
}

static void look_at_group(void *context, uint32_t worker, uint32_t index) {
    photo_job *job = context;
    photo_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    tit_photo_group g = group_at(job, index);
    int16_t *rows[2][TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        rows[0][c] = w->strip.samples[c];
        rows[1][c] = w->strip.samples[c] + w->strip.stride;
    }
    g.transform = tit_photo_choose_transform(&g, SAMPLED_ROWS, rows[0], rows[1], job->limits.plain);
    job->transforms[index] = g.transform;
    if (job->seen != NULL) {
        keep_group(job, worker, &g);
    } else {
        probe_group(job, w, &g, index);
    }
}

/* Cuts a channel into regions by what is known of it. */
static void cut_channel(void *context, uint32_t worker, uint32_t channel) {
    (void)worker;
    photo_job *job = context;
    const size_t boxes = job->limits.boxes;
    tit_box_counts *counts = job->workers[0].counts + channel * boxes;
    for (uint32_t i = 0; i < job->threads; ++i) {
        const bool *too_large = job->workers[i].too_large;
        for (size_t box = 0; job->workers[i].is_open && box < boxes; ++box) {
            if (too_large[channel * boxes + box]) {
                tit_photo_forbid_weighted(&counts[box]);
            }
        }
    }
    tit_photo_cut_channel(&job->cuts[channel], counts, channel, &job->limits);
}

/* Adds up what all threads counted in a part of a channel's boxes. Whoever ends a channel cuts it. */
static void add_part(void *context, uint32_t worker, uint32_t index) {
    photo_job *job = context;
    const uint32_t channel = index / PARTS;
    const uint32_t part = index % PARTS;
    const uint32_t boxes = job->limits.boxes;
    const size_t first = (size_t)channel * boxes + boxes * part / PARTS;
    const size_t last = (size_t)channel * boxes + boxes * (part + 1U) / PARTS;
    for (uint32_t i = 1; i < job->threads; ++i) {
        for (size_t box = first; job->workers[i].is_open && box < last; ++box) {
            for (uint32_t g = 0; g < TIT_GUESSES; ++g) {
                uint32_t *sum = job->workers[0].counts[box].of[g];
                const uint32_t *more = job->workers[i].counts[box].of[g];
                for (uint32_t k = 0; k < sizeof(tit_token_counts) / sizeof *sum; ++k) {
                    sum[k] += more[k];
                }
            }
        }
    }
    if (atomic_fetch_sub(&job->parts_left[channel], 1U) == 1U) {
        cut_channel(job, worker, channel);
    }
}

/* The start of a stream: the shared tree, the constants of the weighted predictor and the transform of the colours. */
static void put_stream_header(tit_bits *out, tit_transform transform) {
    static const tit_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    const tit_weighting *k = &tit_photo_weighting;
    tit_put(out, 1U, 1U);
    tit_put(out, 0U, 1U);
    for (uint32_t i = 0; i < sizeof k->error; ++i) {
        tit_put(out, k->error[i], 5U);
    }
    for (uint32_t i = 0; i < sizeof k->third; ++i) {
        tit_put(out, k->third[i], 5U);
    }
    for (uint32_t i = 0; i < sizeof k->weight; ++i) {
        tit_put(out, k->weight[i], 4U);
    }
    tit_put(out, 1U, 2U);
    tit_put(out, 0U, 7U); /* a colour transform of the channels from 0 on */
    tit_put_u32(out, &transform_field, (uint32_t)transform);
}

/* Gives the numbers of a row their codes. False when the weighted guess left one that is too large. */
static inline __attribute__((always_inline)) bool pack_row(const uint32_t *restrict packing,
                                                           const uint16_t *restrict cells,
                                                           const uint32_t *restrict numbers, uint32_t width,
                                                           tit_packed *restrict out) {
    uint32_t seen = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t place = packing[cells[x]];
        seen |= numbers[x];
        out[x] = (tit_packed)(place >> 16U | numbers[x] >> (place & 31U));
    }
    return (seen & 0xFFFFU) < TIT_PHOTO_NUMBERS;
}

/* The same for samples that were kept, in the memory where they stand. */
static inline __attribute__((always_inline)) void pack_kept(const uint32_t *packing, const seen_sample *seen,
                                                            size_t count, uint8_t *out) {
    tit_packed nothing[RUN];
    for (uint32_t k = 0; k < RUN; ++k) {
        nothing[k] = (tit_packed)(packing[0] >> 16U);
    }
    for (size_t i = 0; i < count;) {
        const size_t end = (count - i < RUN) ? count : i + RUN;
        if (end - i == RUN && is_nothing(seen + i)) {
            memcpy(out + i * sizeof *nothing, nothing, sizeof nothing);
            i = end;
            continue;
        }
        for (; i < end; ++i) {
            const seen_sample v = seen[i];
            const uint32_t place = packing[v >> SEEN_CELL];
            const tit_packed packed = (tit_packed)(place >> 16U | (v >> (place & 31U) & (TIT_PHOTO_NUMBERS - 1U)));
            memcpy(out + i * sizeof packed, &packed, sizeof packed);
        }
    }
}

#if TIT_X86
TIT_AVX2 static bool pack_row_fast(const uint32_t *packing, const uint16_t *cells, const uint32_t *numbers,
                                   uint32_t width, tit_packed *out) {
    return pack_row(packing, cells, numbers, width, out);
}

TIT_AVX2 static void pack_kept_fast(const uint32_t *packing, const seen_sample *seen, size_t count, uint8_t *out) {
    pack_kept(packing, seen, count, out);
}
#else
#define pack_row_fast pack_row
#define pack_kept_fast pack_kept
#endif

/* Writes down the numbers of a group in their order. */
static void pack_group(photo_job *job, uint32_t worker, const tit_photo_group *g, tit_packed *numbers) {
    const bool plain = job->limits.plain;
    tit_strip *s = &job->workers[worker].strip;
    tit_strip_begin(s);
    while (tit_strip_next(s, g, plain)) {
        for (uint32_t c = 0; c < g->channels; ++c) {
            tit_strip_predict(s, g, c, plain);
            const uint32_t *packing = job->packing + (size_t)c * TIT_CHANNEL_CELLS;
            tit_packed *out = numbers + ((size_t)c * g->height + s->first) * g->width;
            for (uint32_t row = 0; row < s->rows; ++row) {
                const uint16_t *cells = s->cells + row * s->stride;
                const uint32_t *from = s->numbers + row * s->stride;
                if (!(plain ? pack_row(packing, cells, from, g->width, out)
                            : pack_row_fast(packing, cells, from, g->width, out)) &&
                    !job->knows_too_large) {
                    note_too_large(job, worker, c, row, g->width);
                }
                out += g->width;
            }
        }
    }
}

/* The same from what was kept of the group, whose memory it takes over. */
static const tit_packed *pack_seen(const photo_job *job, const tit_photo_group *g) {
    const size_t area = (size_t)g->width * g->height;
    const seen_sample *seen = seen_of(job, g);
    uint8_t *out = (uint8_t *)seen_of(job, g);
    for (uint32_t c = 0; c < g->channels; ++c) {
        const uint32_t *packing = job->packing + (size_t)c * TIT_CHANNEL_CELLS;
        uint8_t *to = out + c * area * sizeof(tit_packed);
        if (job->limits.plain) {
            pack_kept(packing, seen + c * area, area, to);
        } else {
            pack_kept_fast(packing, seen + c * area, area, to);
        }
    }
    return (const tit_packed *)(const void *)out;
}

/* Several streams at once are faster, but threads that get few groups end more evenly with less at a time. */
static uint32_t choose_batch(uint32_t groups, uint32_t threads) {
    enum { MANY = 16 };
    return (threads == 1U || groups / threads >= MANY) ? TIT_STREAMS : TIT_STREAMS / 2;
}

static uint32_t batch_count(const photo_job *job) {
    return (job->count + job->batch - 1U) / job->batch;
}

static void write_batch(void *context, uint32_t worker, uint32_t batch) {
    photo_job *job = context;
    photo_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    const size_t most = job->group_numbers;
    tit_stream streams[TIT_STREAMS];
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        streams[i] = (tit_stream){.numbers = w->numbers, .room = w->room};
        const uint32_t index = batch * job->batch + i;
        if (i >= job->batch || index >= job->count) {
            continue;
        }
        streams[i].room = w->room + i * tit_stream_room(most);
        const tit_photo_group g = group_at(job, index);
        if (job->seen != NULL) {
            streams[i].numbers = pack_seen(job, &g);
        } else {
            tit_packed *numbers = w->numbers + i * most;
            pack_group(job, worker, &g, numbers);
            streams[i].numbers = numbers;
        }
        streams[i].out = &job->photo->group_bits[index];
        if (!tit_bits_reserve(streams[i].out, HEADER_BYTES)) {
            atomic_store(&job->failed, true);
            return;
        }
        put_stream_header(streams[i].out, g.transform);
        streams[i].count = (size_t)g.width * g.height * g.channels;
        streams[i].is_sparse = job->pixels->cells != NULL;
    }
    if (atomic_load_explicit(&job->too_large, memory_order_relaxed)) {
        return; /* all has to be written again, but every place has to be known */
    }
    tit_stream_write(job->codes, streams, job->limits.plain);
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        if (streams[i].failed) {
            atomic_store(&job->failed, true);
        }
    }
}

/* The tree and the codes, and in a picture of several groups the header of an empty stream behind them. */
static bool put_shared(photo_job *job, tit_pool *pool, tit_bits *out) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    uint8_t *map = tit_new(TIT_TREE_LEAVES);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && map != NULL && tit_bits_reserve(out, HEADER_BYTES);
    if (ok) {
        tit_put(out, 1U, 1U); /* default quantisation */
        tit_put(out, 1U, 1U); /* a shared tree */
        ok = tit_put_tree(out, &job->plan.tree, map, &leaves, scratch) && tit_bits_reserve(out, HEADER_BYTES);
    }
    if (ok) {
        tit_put(out, 0U, 1U); /* no copies */
        ok = leaves == 1U || tit_put_context_map(out, map, leaves, scratch);
    }
    ok = ok && tit_stream_put_codes(out, pool, &job->plan, job->codes) && tit_bits_reserve(out, HEADER_BYTES);
    if (ok && job->count > 1U) {
        tit_put(out, 3U, 4U); /* the shared tree, usual constants, no transforms */
        tit_put(out, TIT_ANS_INITIAL, 32U); /* some readers want the state even of a stream without samples */
        tit_align(out);
    }
    tit_drop(map);
    tit_drop(scratch);
    return ok;
}

static bool open_job(photo_job *job, tit_pool *pool) {
    const tit_pixels *pixels = job->pixels;
    const uint32_t widest = (pixels->width < job->group_dim) ? pixels->width : job->group_dim;
    const uint32_t highest = (pixels->height < job->group_dim) ? pixels->height : job->group_dim;
    const size_t numbers = (size_t)widest * highest * job->limits.channels;
    job->group_numbers = numbers;
    job->boxes = (size_t)job->limits.channels * job->limits.boxes;
    job->threads = tit_pool_threads(pool);
    job->batch = choose_batch(job->count, job->threads);
    job->workers = tit_new_zeroed(job->threads, sizeof *job->workers);
    job->transforms = tit_new_zeroed(job->count, sizeof *job->transforms);
    job->codes = tit_new(sizeof *job->codes);
    job->photo->groups = tit_new_zeroed(job->count, sizeof *job->photo->groups);
    job->photo->group_bits = tit_new_zeroed(job->count, sizeof *job->photo->group_bits);
    bool ok = job->workers != NULL && job->transforms != NULL && job->codes != NULL && job->photo->groups != NULL &&
              job->photo->group_bits != NULL;
    const uint64_t area = (uint64_t)pixels->width * pixels->height;
    if (ok && !job->is_light && area <= ((pixels->cells != NULL) ? KEPT_SHEET_PIXELS : KEPT_PIXELS)) {
        job->seen = tit_new((size_t)pixels->width * pixels->height * job->limits.channels * sizeof *job->seen);
        ok = job->seen != NULL;
    }
    for (uint32_t n = 0; n < TIT_PHOTO_NUMBERS;) {
        const tit_token t = tit_tokenize(tit_photo_configs[0], n); /* the first number of the token */
        memset(job->token_of + n, (int)t.token, (size_t)1U << t.extra_bits);
        n += 1U << t.extra_bits;
    }
    tit_grid_list_boxes(job->limits.grids[0], job->box_of[0]);
    tit_grid_list_boxes(job->limits.grids[1], job->box_of[1]);
    return ok;
}

static void close_job(photo_job *job) {
    for (uint32_t i = 0; job->workers != NULL && i < job->threads; ++i) {
        tit_drop(job->workers[i].counts);
        tit_drop(job->workers[i].too_large);
        tit_drop(job->workers[i].numbers);
        tit_drop(job->workers[i].room);
        tit_strip_close(&job->workers[i].strip);
    }
    tit_drop(job->workers);
    tit_drop(job->transforms);
    tit_drop(job->codes);
    tit_drop(job->seen);
}

/* Forgets what the groups hold already, but for the memory. */
static void clear_groups(photo_job *job) {
    for (uint32_t i = 0; i < job->count; ++i) {
        tit_bits *bits = &job->photo->group_bits[i];
        *bits = (tit_bits){.data = bits->data, .capacity = bits->capacity};
    }
}

static bool make_plan(photo_job *job, tit_pool *pool) {
    if (!tit_photo_make_plan(&job->plan, job->workers[0].counts, job->cuts, &job->limits)) {
        return false;
    }
    const uint32_t boxes = job->limits.boxes;
    const uint32_t step =
        (job->seen != NULL) ? TIT_PHOTO_NUMBER_BITS : 16U; /* from one guess's number to the other's */
    for (uint32_t c = 0; c < job->limits.channels; ++c) {
        const uint16_t *box_of = boxes_of(job, c);
        uint32_t packing[TIT_CHANNEL_CELLS];
        for (uint32_t box = 0; box < boxes; ++box) {
            const tit_cell_plan plan = job->plan.boxes[c * boxes + box];
            packing[box] = plan.guess * step | (uint32_t)plan.code << (16U + TIT_PHOTO_NUMBER_BITS);
        }
        for (uint32_t cell = 0; cell < TIT_CHANNEL_CELLS; ++cell) {
            job->packing[c * TIT_CHANNEL_CELLS + cell] = packing[box_of[cell]];
        }
    }
    tit_photo *photo = job->photo;
    photo->shared_bits = (tit_bits){.data = photo->shared_bits.data, .capacity = photo->shared_bits.capacity};
    return put_shared(job, pool, (job->count > 1U) ? &photo->shared_bits : &photo->group_bits[0]);
}

static bool is_for_lanes(const photo_job *job) {
    return job->is_light && !job->limits.plain && tit_light_suits(job->count, job->threads);
}

static bool write_in_lanes(photo_job *job, tit_pool *pool) {
    tit_light_photo *photo = tit_new(sizeof *photo);
    bool ok = photo != NULL;
    for (uint32_t i = 0; ok && i < job->count; ++i) {
        tit_bits *out = &job->photo->group_bits[i];
        ok = tit_bits_reserve(out, HEADER_BYTES);
        if (ok) {
            put_stream_header(out, job->transforms[i]);
        }
    }
    if (ok) {
        *photo = (tit_light_photo){
            .pixels = job->pixels,
            .transforms = job->transforms,
            .channels = job->limits.channels,
            .group_dim = job->group_dim,
            .codes = job->codes,
            .code_count = job->plan.codes,
        };
        for (uint32_t i = 0; i < job->limits.channels * TIT_CHANNEL_CELLS; ++i) {
            photo->places[i] = job->packing[i] >> 16U | (((job->packing[i] & 31U) != 0U) ? 0xFFFF0000U : 0U);
        }
        ok = tit_light_write(photo, pool, job->photo->group_bits);
    }
    tit_drop(photo);
    return ok;
}

static bool run_job(photo_job *job, tit_pool *pool) {
    tit_photo *photo = job->photo;
    if (job->pixels->cells != NULL && !job->is_light &&
        !tit_photo_choose_ways(job->limits.is_light, pool, job->pixels, job->group_dim, job->limits.plain)) {
        return false;
    }
    tit_pool_run(pool, job->count, look_at_group, job);
    atomic_store(&job->too_large, false);
    if (atomic_load(&job->failed) || open_worker(job, 0U) == NULL) {
        return false;
    }
    for (uint32_t c = 0; c < job->limits.channels; ++c) {
        atomic_store(&job->parts_left[c], PARTS);
    }
    tit_pool_run(pool, job->limits.channels * PARTS, add_part, job);
    if (!make_plan(job, pool)) {
        return false;
    }
    if (is_for_lanes(job)) {
        if (!write_in_lanes(job, pool)) {
            return false;
        }
    } else {
        tit_pool_run(pool, batch_count(job), write_batch, job);
    }
    if (atomic_exchange(&job->too_large, false)) {
        /* By now every such place is known. */
        clear_groups(job);
        tit_pool_run(pool, job->limits.channels, cut_channel, job);
        if (!make_plan(job, pool)) {
            return false;
        }
        job->knows_too_large = true;
        tit_pool_run(pool, batch_count(job), write_batch, job);
    }
    photo->shared = (tit_section){.data = photo->shared_bits.data, .size = photo->shared_bits.len};
    for (uint32_t i = 0; i < job->count; ++i) {
        photo->groups[i] = (tit_section){.data = photo->group_bits[i].data, .size = photo->group_bits[i].len};
    }
    return !atomic_load(&job->failed);
}

bool tit_photo_code_by_contexts(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                bool is_light, bool plain) {
    const uint32_t columns = (pixels->width + group_dim - 1U) / group_dim;
    const uint32_t rows = (pixels->height + group_dim - 1U) / group_dim;
    const uint64_t area = (uint64_t)pixels->width * pixels->height;
    const uint32_t channels = pixels->has_alpha ? 4U : 3U;
    const uint64_t nodes = TIT_TREE_FREE_NODES + area * channels / TIT_TREE_NODE_SAMPLES;
    const uint64_t codes = LEAST_CODES + area * channels / CODE_NUMBERS;
    const uint32_t most_codes = is_light ? LIGHT_CODES : TIT_PHOTO_MAX_CODES;
    const uint64_t probe = (uint64_t)group_dim * ((pixels->cells != NULL) ? PROBED_SHEET_PIXELS : PROBED_PIXELS) / area;
    const uint32_t least_probe = group_dim / ((pixels->cells != NULL) ? SHEET_PROBE_SHARE : PROBE_SHARE);
    const uint32_t probe_rows =
        (probe < least_probe) ? least_probe : (uint32_t)probe / TIT_PHOTO_STRIP * TIT_PHOTO_STRIP;
    tit_photo made = {.group_count = columns * rows};
    photo_job *job = tit_new_zeroed(1U, sizeof *job);
    if (job == NULL) {
        return false;
    }
    job->pixels = pixels;
    job->group_dim = group_dim;
    job->columns = columns;
    job->count = columns * rows;
    job->photo = &made;
    job->probe_rows = probe_rows;
    job->limits = (tit_plan_limits){
        .grids = {tit_photo_choose_grid(area, false), tit_photo_choose_grid(area, true)},
        .channels = channels,
        .most_codes = (codes < most_codes) ? (uint32_t)codes : most_codes,
        .share = (!is_light && area <= ((pixels->cells != NULL) ? KEPT_SHEET_PIXELS : KEPT_PIXELS))
                     ? 1.0F
                     : (float)group_dim / (float)probe_rows,
        .max_leaves = (nodes / 2U < TIT_TREE_LEAVES) ? (uint32_t)nodes / 2U : TIT_TREE_LEAVES,
        .plain = plain,
    };
    for (uint32_t c = 0; c < channels; ++c) {
        job->limits.is_light[c] = is_light;
    }
    job->limits.boxes = tit_grid_boxes(job->limits.grids[is_light ? 1 : 0]);
    job->is_light = is_light;
    const bool ok = open_job(job, pool) && run_job(job, pool);
    close_job(job);
    tit_drop(job);
    if (!ok) {
        tit_photo_release(&made);
        return false;
    }
    *photo = made;
    return true;
}
