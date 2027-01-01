#include "photo_ways.h"

#include <stdatomic.h>

#include "logarithm.h"
#include "memory.h"
#include "photo_plan.h"

enum {
    LEAST_PIXELS = 1 << 12, /* of a sheet that is worth a look */
    SAMPLED_ROWS = 16, /* of a group, to choose its transform */
    BANDS = 8, /* strips of rows that are looked at in all groups together, about, and at least one in each */
    MOST_BANDS = 4, /* in a group */
    CELLS = TIT_ERROR_LEVELS * TIT_SLOPE_LEVELS, /* at most: the channel before says the same whatever the way */
};

/* What the numbers of a channel are: those of the usual way, for either guess, and those of the light way. */
typedef enum way {
    BY_WEIGHTED,
    BY_GRADIENT,
    LIGHT,
    WAYS,
} way;

typedef struct ways_worker {
    tit_strip strip;
    tit_token_counts *counts; /* cell by cell for each way of each channel */
    bool is_open;
} ways_worker;

typedef struct ways_job {
    const tit_pixels *pixels;
    uint32_t channels;
    uint32_t group_dim;
    uint32_t count; /* of groups */
    bool plain;
    uint8_t token_of[TIT_PHOTO_NUMBERS];
    ways_worker *workers;
    _Atomic bool failed;
} ways_job;

static size_t place_of(uint32_t channel, way w, uint32_t cell) {
    return ((size_t)channel * WAYS + (size_t)w) * CELLS + cell;
}

static ways_worker *open_worker(ways_job *job, uint32_t worker) {
    ways_worker *w = &job->workers[worker];
    if (!w->is_open && !atomic_load_explicit(&job->failed, memory_order_relaxed)) {
        const uint32_t widest = (job->pixels->width < job->group_dim) ? job->pixels->width : job->group_dim;
        w->counts = tit_new_zeroed(place_of(job->channels, BY_WEIGHTED, 0U), sizeof *w->counts);
        w->is_open = tit_strip_open(&w->strip, widest, job->channels) && w->counts != NULL;
        w->strip.is_sparse = true;
    }
    if (!w->is_open) {
        atomic_store(&job->failed, true);
        return NULL;
    }
    return w;
}

static uint32_t token_of(const ways_job *job, uint32_t numbers, tit_guess guess) {
    const uint32_t number = tit_number(numbers, guess);
    return job->token_of[(number < TIT_PHOTO_NUMBERS) ? number : TIT_PHOTO_NUMBERS - 1U];
}

static void count_row(const ways_job *job, ways_worker *w, uint32_t channel, uint32_t row, uint32_t width) {
    const tit_strip *s = &w->strip;
    const uint32_t *numbers = s->numbers + row * s->stride;
    const uint16_t *cells = s->cells + row * s->stride;
    const bool is_light = s->is_light[channel];
    const uint32_t slopes = tit_slope_levels(is_light);
    tit_token_counts *gradients = w->counts + place_of(channel, is_light ? LIGHT : BY_GRADIENT, 0U);
    tit_token_counts *weighted = w->counts + place_of(channel, BY_WEIGHTED, 0U);
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t level = cells[x] / (TIT_BEFORE_LEVELS * slopes);
        const uint32_t cell = level * slopes + cells[x] % slopes;
        gradients[cell][token_of(job, numbers[x], TIT_GUESS_GRADIENT)] += 1U;
        if (!is_light) {
            weighted[cell][token_of(job, numbers[x], TIT_GUESS_WEIGHTED)] += 1U;
        }
    }
}

/* Counts some rows behind one that only leads in, in both ways. */
static void look_at_band(const ways_job *job, ways_worker *w, const tit_photo_group *band, bool is_top) {
    tit_strip *s = &w->strip;
    tit_strip_begin(s);
    while (tit_strip_next(s, band, job->plain)) {
        for (uint32_t c = 0; c < 2U * job->channels; ++c) {
            const uint32_t channel = c / 2U;
            s->is_light[channel] = c % 2U == 0U; /* first, as the errors for the next rows are those left last */
            tit_strip_predict(s, band, channel, job->plain);
            for (uint32_t row = 0; row < s->rows && (s->first > 0U || is_top); ++row) {
                count_row(job, w, channel, row, band->width);
            }
        }
    }
}

static void look_at_group(void *context, uint32_t worker, uint32_t index) {
    enum { STEP = 89 }; /* so that the bands of neighbours lie at different heights */
    ways_job *job = context;
    ways_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    tit_photo_group g = tit_photo_group_at(job->pixels, job->channels, job->group_dim, index);
    int16_t *rows[2][TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        rows[0][c] = w->strip.samples[c];
        rows[1][c] = w->strip.samples[c] + w->strip.stride;
    }
    g.transform = tit_photo_choose_transform(&g, SAMPLED_ROWS, rows[0], rows[1], job->plain);
    if (g.height <= TIT_PHOTO_STRIP + 1U) {
        look_at_band(job, w, &g, true);
        return;
    }
    const uint32_t room = g.height - TIT_PHOTO_STRIP;
    const uint32_t share = (BANDS + job->count - 1U) / job->count;
    const uint32_t bands = (share < MOST_BANDS) ? share : MOST_BANDS;
    for (uint32_t i = 0; i < bands; ++i) {
        const uint32_t top = (index * STEP + i * room / bands) % room;
        tit_photo_group band = g;
        band.y += top;
        band.height = TIT_PHOTO_STRIP + 1U;
        look_at_band(job, w, &band, top == 0U);
    }
}

/* What the numbers of a cell take with a code of their own. */
static float bits_of(const uint32_t *counts, const uint8_t *extra_bits) {
    float bits = 0.0F;
    uint32_t total = 0;
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
        if (counts[t] > 0U) {
            const float count = (float)counts[t];
            bits += count * ((float)extra_bits[t] - tit_log2(counts[t]));
            total += counts[t];
        }
    }
    return (total > 0U) ? bits + (float)total * tit_log2(total) : 0.0F;
}

/* What is counted of a channel takes this much in the usual way, and this in the light one. */
static void price_channel(const ways_job *job, uint32_t channel, const uint8_t *extra_bits, float *usual,
                          float *light) {
    tit_token_counts *counts = job->workers[0].counts;
    *usual = 0.0F;
    *light = 0.0F;
    for (uint32_t cell = 0; cell < CELLS; ++cell) {
        const float weighted = bits_of(counts[place_of(channel, BY_WEIGHTED, cell)], extra_bits);
        const float gradient = bits_of(counts[place_of(channel, BY_GRADIENT, cell)], extra_bits);
        *usual += (weighted < gradient) ? weighted : gradient;
        *light += bits_of(counts[place_of(channel, LIGHT, cell)], extra_bits);
    }
}

/* Takes the channels that cost least more, until all of them together would cost too much. */
static void choose(const ways_job *job, const uint8_t *extra_bits, bool is_light[TIT_PHOTO_CHANNELS]) {
    const float most = 0.025F; /* of all bits of the sheet */
    float more[TIT_PHOTO_CHANNELS];
    float left = 0.0F;
    for (uint32_t c = 0; c < job->channels; ++c) {
        float usual;
        float light;
        price_channel(job, c, extra_bits, &usual, &light);
        more[c] = light - usual;
        left += usual * most;
    }
    for (uint32_t i = 0; i < job->channels; ++i) {
        uint32_t best = TIT_PHOTO_CHANNELS;
        for (uint32_t c = 0; c < job->channels; ++c) {
            best = (!is_light[c] && (best == TIT_PHOTO_CHANNELS || more[c] < more[best])) ? c : best;
        }
        if (more[best] > left) {
            return;
        }
        is_light[best] = true;
        left -= more[best];
    }
}

static void add_counts(const ways_job *job, uint32_t threads) {
    const size_t count = place_of(job->channels, BY_WEIGHTED, 0U);
    for (uint32_t i = 1; i < threads; ++i) {
        for (size_t k = 0; job->workers[i].is_open && k < count; ++k) {
            for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
                job->workers[0].counts[k][t] += job->workers[i].counts[k][t];
            }
        }
    }
}

bool tit_photo_choose_ways(bool is_light[TIT_PHOTO_CHANNELS], tit_pool *pool, const tit_pixels *pixels,
                           uint32_t group_dim, bool plain) {
    memset(is_light, 0, TIT_PHOTO_CHANNELS * sizeof *is_light);
    if ((uint64_t)pixels->width * pixels->height < LEAST_PIXELS) {
        return true;
    }
    const uint32_t threads = tit_pool_threads(pool);
    ways_job job = {
        .pixels = pixels,
        .channels = pixels->has_alpha ? 4U : 3U,
        .group_dim = group_dim,
        .count = ((pixels->width + group_dim - 1U) / group_dim) * ((pixels->height + group_dim - 1U) / group_dim),
        .plain = plain,
        .workers = tit_new_zeroed(threads, sizeof *job.workers),
    };
    if (job.workers == NULL) {
        return false;
    }
    uint8_t extra_bits[TIT_PHOTO_TOKENS] = {0};
    for (uint32_t n = 0; n < TIT_PHOTO_NUMBERS; ++n) {
        const tit_token t = tit_tokenize(tit_photo_configs[0], n);
        job.token_of[n] = (uint8_t)t.token;
        extra_bits[t.token] = (uint8_t)t.extra_bits;
    }
    tit_pool_run(pool, job.count, look_at_group, &job);
    const bool ok = !atomic_load(&job.failed) && open_worker(&job, 0U) != NULL;
    if (ok) {
        add_counts(&job, threads);
        choose(&job, extra_bits, is_light);
    }
    for (uint32_t i = 0; i < threads; ++i) {
        tit_drop(job.workers[i].counts);
        tit_strip_close(&job.workers[i].strip);
    }
    tit_drop(job.workers);
    return ok;
}
