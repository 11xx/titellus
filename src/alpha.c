#include "alpha.h"

#include <stdatomic.h>
#include <string.h>

#include "cpu.h"
#include "deep.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    BAND_ROWS = 128,
    VALUES = 256,
    CHANNELS = 4,
    ALPHA_SHIFT = 24,
};

typedef struct alpha_band {
    tit_step *steps;
    size_t capacity;
    uint32_t *ends;
    bool used[VALUES];
} alpha_band;

typedef struct alpha_work {
    const tit_view *view;
    alpha_band *bands;
    uint8_t places[VALUES]; /* of each value in the palette */
    _Atomic bool failed;
} alpha_work;

static uint32_t rows_of(const alpha_work *w, uint32_t band) {
    const uint32_t left = w->view->height - band * BAND_ROWS;
    return (left < BAND_ROWS) ? left : BAND_ROWS;
}

/* Adds a step at each pixel from first on whose alpha is not that of the pixel before it, and gives their number. */
static uint32_t find_steps(const uint8_t *row, uint32_t first, uint32_t end, tit_step *to) {
    uint32_t count = 0;
    for (uint32_t x = first; x < end; ++x) {
        const uint32_t here = row[(size_t)x * CHANNELS + 3U];
        if (here != row[(size_t)x * CHANNELS - 1U]) {
            to[count++] = (tit_step){.x = x, .colour = here};
        }
    }
    return count;
}

#if TIT_VECTORS
TIT_AVX2 static uint32_t find_steps_avx2(const uint8_t *row, uint32_t first, uint32_t end, tit_step *to) {
    uint32_t count = 0;
    uint32_t x = first;
    for (; x + 8U <= end; x += 8U) {
        const uint8_t *at = row + (size_t)x * CHANNELS;
        const __m256i here = _mm256_loadu_si256((const __m256i *)(const void *)at);
        const __m256i before = _mm256_loadu_si256((const __m256i *)(const void *)(at - CHANNELS));
        const __m256i change = _mm256_srli_epi32(_mm256_xor_si256(here, before), ALPHA_SHIFT);
        const __m256i same = _mm256_cmpeq_epi32(change, _mm256_setzero_si256());
        uint32_t steps = ~(uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(same)) & 255U;
        for (; steps != 0U; steps &= steps - 1U) {
            const uint32_t k = (uint32_t)__builtin_ctz(steps);
            to[count++] = (tit_step){.x = x + k, .colour = at[(size_t)k * CHANNELS + 3U]};
        }
    }
    return count + find_steps(row, x, end, to + count);
}
#endif

uint32_t tit_find_alpha_steps(const uint8_t *row, uint32_t width, tit_step *to) {
    to[0] = (tit_step){.x = 0U, .colour = row[3]};
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        return 1U + find_steps_avx2(row, 1U, width, to + 1);
    }
#endif
    return 1U + find_steps(row, 1U, width, to + 1);
}

static void read_band(void *context, uint32_t worker, uint32_t index) {
    alpha_work *w = context;
    alpha_band *b = &w->bands[index];
    const uint32_t rows = rows_of(w, index);
    const uint32_t width = w->view->width;
    uint32_t count = 0;
    (void)worker;
    b->ends = tit_new(rows * sizeof *b->ends);
    bool ok = b->ends != NULL;
    for (uint32_t y = 0; ok && y < rows; ++y) {
        const uint8_t *row = w->view->pixels + (size_t)(index * BAND_ROWS + y) * w->view->stride;
        tit_step *steps = tit_grow(b->steps, &b->capacity, (size_t)count + width, sizeof *steps);
        ok = steps != NULL;
        if (!ok) {
            break;
        }
        b->steps = steps;
        count += tit_find_alpha_steps(row, width, steps + count);
        b->ends[y] = count;
    }
    if (!ok) {
        atomic_store(&w->failed, true);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        b->used[b->steps[i].colour] = true;
    }
}

static void place_band(void *context, uint32_t worker, uint32_t index) {
    alpha_work *w = context;
    alpha_band *b = &w->bands[index];
    (void)worker;
    for (uint32_t i = 0; i < b->ends[rows_of(w, index) - 1U]; ++i) {
        b->steps[i].colour = w->places[b->steps[i].colour];
    }
}

/* The values that occur, in their order. Gives their number. */
static uint32_t fill_palette(alpha_work *w, uint32_t band_count, int32_t *palette) {
    uint8_t values[VALUES];
    uint32_t count = 0;
    for (uint32_t v = 0; v < VALUES; ++v) {
        bool used = false;
        for (uint32_t b = 0; b < band_count; ++b) {
            used = used || w->bands[b].used[v];
        }
        if (used) {
            w->places[v] = (uint8_t)count;
            values[count++] = (uint8_t)v;
        }
    }
    const uint32_t colours = w->view->format->is_grey ? 1U : 3U;
    memset(palette, 0, (size_t)colours * count * sizeof *palette); /* black below the colours of the page */
    for (uint32_t i = 0; i < count; ++i) {
        palette[colours * count + i] = (w->view->deep != NULL) ? w->view->deep->alphas[values[i]] : values[i];
    }
    return count;
}

bool tit_code_alpha(tit_indexed_code *code, tit_pool *pool, const tit_view *view) {
    const uint32_t band_count = (view->height + BAND_ROWS - 1U) / BAND_ROWS;
    int32_t palette[CHANNELS * VALUES];
    alpha_work w = {
        .view = view,
        .bands = tit_new_zeroed(band_count, sizeof *w.bands),
    };
    tit_step_rows *rows = tit_new(band_count * sizeof *rows);
    bool ok = w.bands != NULL && rows != NULL;
    if (ok) {
        tit_pool_run(pool, band_count, read_band, &w);
        ok = !atomic_load(&w.failed);
    }
    if (ok) {
        tit_stepped s = {
            .frame = {.kind = TIT_FRAME_ALPHA,
                      .width = view->width,
                      .height = view->height,
                      .group_dim = TIT_STEPS_GROUP,
                      .has_alpha = true,
                      .is_grey = view->format->is_grey},
            .bands = rows,
            .band_rows = BAND_ROWS,
            .palette = palette,
            .colours = fill_palette(&w, band_count, palette),
            .has_slopes = true,
        };
        s.channels = tit_frame_channels(&s.frame);
        tit_pool_run(pool, band_count, place_band, &w);
        for (uint32_t b = 0; b < band_count; ++b) {
            rows[b] = (tit_step_rows){.steps = w.bands[b].steps, .ends = w.bands[b].ends};
        }
        ok = tit_code_steps(code, pool, &s);
    }
    for (uint32_t b = 0; w.bands != NULL && b < band_count; ++b) {
        tit_drop(w.bands[b].steps);
        tit_drop(w.bands[b].ends);
    }
    tit_drop(w.bands);
    tit_drop(rows);
    return ok;
}
