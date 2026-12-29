#include "photo_sloped.h"

#include <stdatomic.h>

#include "memory.h"
#include "photo_slopes.h"

enum {
    STRIDE = TIT_DEEP_STRIDE,
    CHANNELS = TIT_DEEP_CHANNELS,
    STREAMS = TIT_SLOPE_STREAMS,
    STRIP_ROWS = 8, /* that are looked at together, the first two only for those below them */
    STRIP_STEP = 64, /* from one strip to the next */
    CONTEXTS = CHANNELS * TIT_SLOPE_CELLS + 1, /* the last one is that of the lists */
    SEEN = CHANNELS * TIT_SLOPE_CELLS * TIT_SLOPE_GUESSES,
    ROOM = TIT_DEEP_GROUP * TIT_DEEP_GROUP * CHANNELS * TIT_SLOPE_NUMBER_BYTES + TIT_SLOPE_SLACK, /* of a stream */
    ROWS_AT_ONCE = TIT_SLOPE_CHUNK / TIT_DEEP_GROUP,
};

typedef struct sloped_worker {
    tit_deep_samples samples[STREAMS];
    tit_slope_sizes *sizes; /* of each channel */
    uint32_t (*seen)[TIT_SLOPE_TOKENS]; /* how often each token was, for each cell with each guess */
    uint32_t *numbers; /* TIT_SLOPE_CHUNK of each stream */
    uint8_t *rooms; /* in which the streams grow */
    bool is_open;
} sloped_worker;

typedef struct sloped_job {
    const tit_deep_groups *g;
    uint32_t threads;
    sloped_worker *workers;
    uint8_t *transforms; /* of each group */
    tit_slope_plan plans[CHANNELS];
    uint32_t tags[CHANNELS][TIT_SLOPE_CELLS]; /* the codes of the cells, as their numbers have them */
    tit_codes codes;
    tit_slope_codes slope_codes;
    tit_bits *groups;
    _Atomic bool failed;
} sloped_job;

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static sloped_worker *open_worker(sloped_job *j, uint32_t worker) {
    sloped_worker *w = &j->workers[worker];
    if (w->is_open || atomic_load(&j->failed)) {
        return w->is_open ? w : NULL;
    }
    w->sizes = tit_new_zeroed(CHANNELS, sizeof *w->sizes);
    w->seen = tit_new_zeroed(SEEN, sizeof *w->seen);
    w->numbers = tit_new((size_t)STREAMS * TIT_SLOPE_CHUNK * sizeof *w->numbers);
    w->rooms = tit_new((size_t)STREAMS * ROOM);
    bool ok = w->sizes != NULL && w->seen != NULL && w->numbers != NULL && w->rooms != NULL;
    for (uint32_t i = 0; i < STREAMS; ++i) {
        ok = tit_deep_open_samples(&w->samples[i]) && ok;
    }
    if (!ok) {
        atomic_store(&j->failed, true);
        return NULL;
    }
    w->is_open = true;
    return w;
}

static void close_workers(sloped_job *j) {
    for (uint32_t i = 0; j->workers != NULL && i < j->threads; ++i) {
        sloped_worker *w = &j->workers[i];
        tit_drop(w->sizes);
        tit_drop(w->seen);
        tit_drop(w->numbers);
        tit_drop(w->rooms);
        for (uint32_t k = 0; k < STREAMS; ++k) {
            tit_drop(w->samples[k].memory);
        }
    }
    tit_drop(j->workers);
}

/* Some rows that are looked at together. */
typedef struct strip {
    uint32_t first;
    uint32_t end;
    uint32_t counted; /* the first one that is no more than there for those below it */
} strip;

static uint32_t strip_count(const tit_extent *e) {
    return (e->height + STRIP_STEP - 1U) / STRIP_STEP;
}

static strip strip_at(const tit_extent *e, uint32_t index) {
    if (e->height <= STRIP_ROWS) {
        return (strip){.end = e->height};
    }
    const uint32_t middle = index * STRIP_STEP + (STRIP_STEP - STRIP_ROWS) / 2U;
    const uint32_t first = (middle < e->height - STRIP_ROWS) ? middle : e->height - STRIP_ROWS;
    return (strip){.first = first, .end = first + STRIP_ROWS, .counted = first + 2U};
}

static_assert((int)TIT_DEEP_PADDING >= (int)TIT_SLOPE_PADDING, "slopes may change what is beside a row");

static tit_slope_rows rows_at(int32_t *samples, uint32_t width, uint32_t y) {
    int32_t *at = samples + (size_t)y * STRIDE;
    return (tit_slope_rows){
        .at = at,
        .up = (y > 0U) ? at - STRIDE : NULL,
        .up_up = (y > 1U) ? at - 2 * STRIDE : NULL,
        .width = width,
    };
}

/* Chooses the transform of a group from its strips, and measures their slopes. */
static void measure_group(void *context, uint32_t worker, uint32_t index) {
    sloped_job *j = context;
    sloped_worker *w = open_worker(j, worker);
    const tit_extent e = tit_deep_extent(j->g, index);
    tit_transform_costs costs = {0};
    if (w == NULL) {
        return;
    }
    const tit_deep_samples *samples = &w->samples[0];
    const bool is_grey = j->g->photo->frame.is_grey;
    for (uint32_t i = 0; i < strip_count(&e); ++i) {
        const strip s = strip_at(&e, i);
        tit_deep_load_rows(j->g, samples, &e, s.first, s.end);
        if (!is_grey) {
            tit_deep_weigh(samples, e.width, s.first + 1U, s.end, 1U, &costs);
        }
    }
    j->transforms[index] = (uint8_t)(is_grey ? (uint32_t)TIT_NO_TRANSFORM : tit_deep_cheaper(&costs));
    for (uint32_t i = 0; i < strip_count(&e); ++i) {
        const strip s = strip_at(&e, i);
        tit_deep_transform(samples, e.width, s.first, s.end, j->transforms[index]);
        for (uint32_t c = 0; c < j->g->channels; ++c) {
            for (uint32_t y = s.counted; y < s.end; ++y) {
                const tit_slope_rows rows = rows_at(tit_deep_channel(j->g, samples, c), e.width, y);
                tit_slopes_measure(&w->sizes[c], &rows);
            }
        }
    }
}

/* Counts the tokens in the strips of a group with each guess. */
static void sample_group(void *context, uint32_t worker, uint32_t index) {
    sloped_job *j = context;
    sloped_worker *w = open_worker(j, worker);
    const tit_extent e = tit_deep_extent(j->g, index);
    for (uint32_t i = 0; w != NULL && i < strip_count(&e); ++i) {
        const strip s = strip_at(&e, i);
        tit_deep_load_rows(j->g, &w->samples[0], &e, s.first, s.end);
        tit_deep_transform(&w->samples[0], e.width, s.first, s.end, j->transforms[index]);
        for (uint32_t k = 0; k < j->g->channels * TIT_SLOPE_GUESSES; ++k) {
            const uint32_t c = k / TIT_SLOPE_GUESSES;
            tit_slope_plan plan = j->plans[c];
            plan.means = (k % TIT_SLOPE_GUESSES == 0U) ? 0U : UINT32_MAX;
            uint32_t tags[TIT_SLOPE_CELLS];
            for (uint32_t cell = 0; cell < TIT_SLOPE_CELLS; ++cell) {
                tags[cell] = cell << TIT_SLOPE_CODE_SHIFT;
            }
            uint32_t *seen = w->seen[(size_t)k * TIT_SLOPE_CELLS];
            for (uint32_t y = s.counted; y < s.end; ++y) {
                const tit_slope_rows rows = rows_at(tit_deep_channel(j->g, &w->samples[0], c), e.width, y);
                tit_slopes_describe(&plan, &rows, tags, w->numbers);
                for (uint32_t x = 0; x < e.width; ++x) {
                    seen[w->numbers[x] >> TIT_SLOPE_TOKEN_SHIFT] += 1U;
                }
            }
        }
    }
}

/* Puts all numbers of some groups of one size before the ends of their streams, last to first. */
static void put_numbers(const sloped_job *j, sloped_worker *w, const tit_extent *e, uint32_t first, uint32_t count,
                        tit_slope_end *ends) {
    const uint32_t *numbers[STREAMS];
    for (uint32_t i = 0; i < count; ++i) {
        numbers[i] = w->numbers + (size_t)i * TIT_SLOPE_CHUNK;
    }
    for (uint32_t c = j->g->channels; c-- > 0U;) {
        for (uint32_t end = e->height; end > 0U;) {
            const uint32_t rows = (end % ROWS_AT_ONCE != 0U) ? end % ROWS_AT_ONCE : (uint32_t)ROWS_AT_ONCE;
            end -= rows;
            for (uint32_t i = 0; i < count; ++i) {
                int32_t *samples = tit_deep_channel(j->g, &w->samples[first + i], c);
                for (uint32_t y = 0; y < rows; ++y) {
                    const tit_slope_rows r = rows_at(samples, e->width, end + y);
                    tit_slopes_describe(&j->plans[c], &r, j->tags[c],
                                        w->numbers + (size_t)i * TIT_SLOPE_CHUNK + (size_t)y * e->width);
                }
            }
            tit_slope_stream_put(&j->slope_codes, numbers, rows * e->width, ends, count);
        }
    }
}

static void write_groups(void *context, uint32_t worker, uint32_t index) {
    sloped_job *j = context;
    sloped_worker *w = open_worker(j, worker);
    const uint32_t first = index * STREAMS;
    const uint32_t count = (j->g->count - first < STREAMS) ? j->g->count - first : STREAMS;
    tit_extent extents[STREAMS];
    tit_slope_end ends[STREAMS];
    if (w == NULL) {
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        extents[i] = tit_deep_extent(j->g, first + i);
        ends[i] = tit_slope_stream_start(w->rooms + (size_t)(i + 1U) * ROOM);
        tit_deep_load_rows(j->g, &w->samples[i], &extents[i], 0U, extents[i].height);
        tit_deep_transform(&w->samples[i], extents[i].width, 0U, extents[i].height, j->transforms[first + i]);
    }
    for (uint32_t i = 0; i < count;) {
        uint32_t next = i + 1U;
        while (next < count && extents[next].width == extents[i].width && extents[next].height == extents[i].height) {
            next += 1U;
        }
        put_numbers(j, w, &extents[i], i, next - i, ends + i);
        i = next;
    }
    for (uint32_t i = 0; i < count; ++i) {
        tit_bits *out = &j->groups[first + i];
        bool ok = tit_bits_reserve(out, 64U);
        if (ok) {
            tit_deep_put_header(j->g, out, j->transforms[first + i]);
            ok = tit_slope_stream_append(out, &ends[i], w->rooms + (size_t)(i + 1U) * ROOM);
        }
        if (!ok) {
            atomic_store(&j->failed, true);
        }
    }
}

/* Chooses limits and guesses from the strips of all groups, and gives the counts for their codes, or null. */
static tit_counts *plan(sloped_job *j, tit_pool *pool) {
    tit_pool_run(pool, j->g->count, measure_group, j);
    for (uint32_t c = 0; c < j->g->channels && !atomic_load(&j->failed); ++c) {
        tit_slope_sizes sum = {{0}, {0}};
        for (uint32_t i = 0; i < j->threads; ++i) {
            for (uint32_t t = 0; j->workers[i].is_open && t < TIT_SLOPE_TOKENS; ++t) {
                sum.inner[t] += j->workers[i].sizes[c].inner[t];
                sum.outer[t] += j->workers[i].sizes[c].outer[t];
            }
        }
        tit_slopes_set_limits(&j->plans[c], &sum);
    }
    tit_pool_run(pool, j->g->count, sample_group, j);
    uint32_t (*seen)[TIT_SLOPE_TOKENS] = NULL; /* that of one worker, to which the others are added */
    for (uint32_t i = 0; i < j->threads && !atomic_load(&j->failed); ++i) {
        const sloped_worker *w = &j->workers[i];
        for (uint32_t k = 0; w->is_open && seen != NULL && k < SEEN * TIT_SLOPE_TOKENS; ++k) {
            seen[k / TIT_SLOPE_TOKENS][k % TIT_SLOPE_TOKENS] += w->seen[k / TIT_SLOPE_TOKENS][k % TIT_SLOPE_TOKENS];
        }
        seen = (w->is_open && seen == NULL) ? w->seen : seen;
    }
    tit_counts *counts = tit_new_zeroed(1U, sizeof *counts);
    if (seen == NULL || counts == NULL || atomic_load(&j->failed)) {
        tit_drop(counts);
        return NULL;
    }
    for (uint32_t c = 0; c < j->g->channels; ++c) {
        tit_slopes_choose(&j->plans[c], seen + (size_t)c * TIT_SLOPE_GUESSES * TIT_SLOPE_CELLS, tit_deep_tokens(j->g),
                          counts->of + (size_t)c * TIT_SLOPE_CELLS);
    }
    return counts;
}

static uint32_t add_channel(void *context, tit_tree *tree, uint32_t channel) {
    const sloped_job *j = context;
    const uint32_t first = channel * TIT_SLOPE_CELLS;
    return tit_slopes_ask(tree, &j->plans[channel], j->codes.map + first, first);
}

static bool code_groups(sloped_job *j, tit_pool *pool, tit_bits *shared) {
    tit_counts *counts = plan(j, pool);
    const tit_deep_shared s = {
        .counts = counts, .contexts = CONTEXTS, .codes = &j->codes, .add_channel = add_channel, .context = j};
    const bool ok = counts != NULL && tit_deep_put_shared(j->g, pool, &s, shared) &&
                    tit_slope_codes_open(&j->slope_codes, &j->codes, tit_deep_tokens(j->g));
    tit_drop(counts);
    if (!ok) {
        return false;
    }
    for (uint32_t k = 0; k < CHANNELS * TIT_SLOPE_CELLS; ++k) {
        j->tags[k / TIT_SLOPE_CELLS][k % TIT_SLOPE_CELLS] = (uint32_t)j->codes.map[k] << TIT_SLOPE_CODE_SHIFT;
    }
    tit_pool_run(pool, (j->g->count + STREAMS - 1U) / STREAMS, write_groups, j);
    return !atomic_load(&j->failed);
}

bool tit_code_sloped(const tit_deep_groups *g, tit_pool *pool, tit_bits *shared, tit_bits *groups) {
    sloped_job j = {.g = g, .threads = tit_pool_threads(pool), .groups = groups};
    j.workers = tit_new_zeroed(j.threads, sizeof *j.workers);
    j.transforms = tit_new_zeroed(g->count, sizeof *j.transforms);
    const bool ok = j.workers != NULL && j.transforms != NULL && code_groups(&j, pool, shared);
    close_workers(&j);
    tit_slope_codes_close(&j.slope_codes);
    tit_free_codes(&j.codes);
    tit_drop(j.transforms);
    return ok;
}
