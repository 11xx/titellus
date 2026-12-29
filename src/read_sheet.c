#include "read_sheet.h"

#include "cpu.h"

#if TIT_X86
#include <immintrin.h>
#endif

enum {
    PLACES = 4,
    LANE_ROWS = 256, /* of one lane at a time that are stored before they are packed; each turn looks up its colours */
    SHARED_ROWS = 32, /* the same for all lanes at once, when these have the same colours */
    BATCH_ROWS = 8, /* and when they hold samples */
    ROWS_AHEAD = 2, /* that are asked for before they are written */
    CACHE_LINE = 64,
};

/* The ink of a palette, low bytes first, and a last one for numbers outside of it. False when one needs more bits. */
static bool fill_tints(tit_read_frame *sheet) {
    const tit_plane *palette = &sheet->shared.planes[0];
    for (uint32_t i = 0; i < palette->width; ++i) {
        uint8_t pixel[2U * PLACES] = {0};
        for (uint32_t k = 0; k < PLACES; ++k) {
            const int32_t plane = sheet->ink_planes[k];
            const int32_t v = (plane == TIT_NO_ALPHA) ? 0 : palette->data[(size_t)plane * palette->stride + i];
            if (v < INT16_MIN || v > INT16_MAX) {
                return false;
            }
            pixel[k] = (uint8_t)((uint32_t)v & UINT8_MAX);
            pixel[PLACES + k] = (uint8_t)((uint32_t)v >> 8U & UINT8_MAX);
        }
        memcpy(&sheet->tints[i], pixel, sizeof pixel);
    }
    sheet->tints[palette->width] = 0U;
    return true;
}

uint8_t *tit_sheet_room(const tit_frame_context *context, const tit_frame_header *header, uint32_t bytes) {
    const size_t pixels = (size_t)header->width * header->height;
    return tit_guard_alloc_untouched(context->guard, pixels + TIT_INK_SPARE, (size_t)2U * bytes);
}

titellus_status tit_sheet_reserve(const tit_frame_context *context, const int32_t *planes, uint32_t bytes,
                                  tit_read_frame *sheet) {
    tit_guard *guard = context->guard;
    const tit_frame_header *f = &sheet->header;
    if (sheet->mixes != NULL && sheet->ink_bytes == bytes &&
        memcmp(sheet->ink_planes, planes, sizeof sheet->ink_planes) == 0) {
        return TITELLUS_OK;
    }
    if (sheet->ink_bytes != bytes) {
        tit_guard_free(guard, sheet->ink);
        sheet->ink = tit_sheet_room(context, f, bytes);
        sheet->ink_bytes = (sheet->ink != NULL) ? bytes : 0U;
    }
    sheet->mixes = (sheet->mixes != NULL) ? sheet->mixes : tit_guard_alloc(guard, tit_frame_groups(f), 1U);
    if (sheet->ink == NULL || sheet->mixes == NULL) {
        return tit_guard_status(guard);
    }
    memset(tit_ink_at(sheet, 0U, f->height), 0, TIT_INK_SPARE);
    memset(sheet->mixes, TIT_MIX_NONE, tit_frame_groups(f));
    memcpy(sheet->ink_planes, planes, sizeof sheet->ink_planes);
    tit_guard_free(guard, sheet->tints);
    sheet->tints = NULL;
    if (tit_frame_is_indexed(context, sheet)) {
        sheet->tints = tit_guard_alloc(guard, (size_t)sheet->shared.planes[0].width + 1U, sizeof *sheet->tints);
        if (sheet->tints == NULL) {
            return tit_guard_status(guard);
        }
        if (!fill_tints(sheet)) {
            tit_guard_free(guard, sheet->tints);
            sheet->tints = NULL;
        }
    }
    return TITELLUS_OK;
}

/* Where the rows of numbers of a group go. */
typedef struct tint_writer {
    const tit_read_frame *sheet;
    tit_area area;
    bool fits;
} tint_writer;

/* These give false when a number lies outside of the palette. */
static inline __attribute__((always_inline)) bool put_tints(const tit_read_frame *sheet, const int32_t *numbers,
                                                            uint32_t width, uint32_t bytes, uint8_t *low) {
    const uint32_t count = sheet->shared.planes[0].width;
    uint8_t *high = low + tit_ink_stride(sheet);
    uint32_t outside = 0;
    for (size_t x = 0; x < width; ++x) {
        const uint32_t n = (uint32_t)numbers[x];
        const uint8_t *tint = (const uint8_t *)&sheet->tints[(n < count) ? n : count];
        outside |= (n >= count) ? 1U : 0U;
        memcpy(low + x * bytes, tint, bytes);
        memcpy(high + x * bytes, tint + PLACES, bytes);
    }
    return outside == 0U;
}

static void take_numbers(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to) {
    tint_writer *w = context;
    uint8_t *low = tit_ink_at(w->sheet, w->area.left, w->area.top + y);
    (void)from;
    (void)to;
    w->fits = ((w->sheet->ink_bytes == 4U) ? put_tints(w->sheet, row, w->area.width, 4U, low)
                                           : put_tints(w->sheet, row, w->area.width, 3U, low)) &&
              w->fits;
}

/* Splits finished planes. False when a sample needs more than 16 bits. */
static bool split_planes(const tit_read_frame *sheet, const tit_plane *planes, tit_area a) {
    const uint32_t bytes = sheet->ink_bytes;
    const size_t stride = tit_ink_stride(sheet);
    uint32_t outside = 0;
    for (uint32_t y = 0; y < a.height; ++y) {
        uint8_t *row = tit_ink_at(sheet, a.left, a.top + y);
        for (uint32_t k = 0; k < bytes; ++k) {
            const int32_t plane = sheet->ink_planes[k];
            const int32_t *from =
                (plane == TIT_NO_ALPHA) ? NULL : planes[plane].data + (size_t)y * planes[plane].stride;
            for (uint32_t x = 0; x < a.width; ++x) {
                const int32_t sample = (from == NULL) ? 0 : from[x];
                const uint32_t v = (uint32_t)sample & UINT16_MAX;
                row[(size_t)x * bytes + k] = (uint8_t)(v & UINT8_MAX);
                row[stride + (size_t)x * bytes + k] = (uint8_t)(v >> 8U);
                outside |= (uint32_t)(sample ^ (int16_t)(uint16_t)v);
            }
        }
    }
    return outside == 0U;
}

static titellus_status read_group(const tit_frame_context *context, tit_read_frame *sheet, uint32_t group) {
    const tit_area area = tit_area_of_group(&sheet->header, group);
    if (sheet->tints != NULL) {
        tint_writer w = {.sheet = sheet, .area = area, .fits = true};
        const tit_row_sink sink = {.take = take_numbers, .context = &w};
        const titellus_status status = tit_frame_read_indices(context, sheet, group, &sink);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (w.fits) {
            sheet->mixes[group] = TIT_MIX_DONE;
            return TITELLUS_OK;
        }
    }
    if (!sheet->local && !sheet->complete) {
        sheet->mixes[group] = TIT_MIX_IMPOSSIBLE; /* its planes have yet to be made */
        return TITELLUS_OK;
    }
    tit_modular samples;
    const titellus_status status = tit_frame_read_group(context, sheet, group, &samples);
    if (status == TITELLUS_OK) {
        sheet->mixes[group] = split_planes(sheet, samples.planes, area) ? TIT_MIX_DONE : TIT_MIX_IMPOSSIBLE;
    }
    tit_modular_close(context->guard, &samples);
    return status;
}

/* Splits a row of samples, four of 16 bits for each pixel. */
static void split_row(const int16_t *from, uint32_t width, uint32_t bytes, uint8_t *low, uint8_t *high) {
    for (size_t x = 0; x < width; ++x) {
        for (uint32_t k = 0; k < bytes; ++k) {
            const uint32_t v = (uint16_t)from[x * PLACES + k];
            low[x * bytes + k] = (uint8_t)(v & UINT8_MAX);
            high[x * bytes + k] = (uint8_t)(v >> 8U);
        }
    }
}

#if TIT_X86
/* The bytes of eight pixels, which stand in 16 bits each; with 3 bytes for a pixel, the last 8 bytes are of no use. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i join_bytes(__m256i first, __m256i second,
                                                                         uint32_t bytes) {
    const __m256i joined = _mm256_permute4x64_epi64(_mm256_packus_epi16(first, second), 0xD8);
    if (bytes == 4U) {
        return joined;
    }
    const __m128i close = _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
    const __m256i closed = _mm256_shuffle_epi8(joined, _mm256_broadcastsi128_si256(close));
    return _mm256_permutevar8x32_epi32(closed, _mm256_setr_epi32(0, 1, 2, 4, 5, 6, 7, 7));
}

/* Writes 32 bytes for eight pixels, so the last pixels of a row are left to the plain way. */
TIT_AVX2 static inline __attribute__((always_inline)) void split_row_by(const int16_t *from, uint32_t width,
                                                                        uint32_t bytes, uint8_t *low, uint8_t *high) {
    enum { STEP = 8, WRITTEN = 32 };
    const __m256i least = _mm256_set1_epi16(UINT8_MAX);
    size_t x = 0;
    for (; x * bytes + WRITTEN <= (size_t)width * bytes; x += STEP) {
        const __m256i first = _mm256_loadu_si256((const __m256i *)(const void *)(from + x * PLACES));
        const __m256i second = _mm256_loadu_si256((const __m256i *)(const void *)(from + (x + STEP / 2U) * PLACES));
        _mm256_storeu_si256((__m256i *)(void *)(low + x * bytes),
                            join_bytes(_mm256_and_si256(first, least), _mm256_and_si256(second, least), bytes));
        _mm256_storeu_si256((__m256i *)(void *)(high + x * bytes),
                            join_bytes(_mm256_srli_epi16(first, 8), _mm256_srli_epi16(second, 8), bytes));
    }
    split_row(from + x * PLACES, width - (uint32_t)x, bytes, low + x * bytes, high + x * bytes);
}

TIT_AVX2 static void split_row_avx2(const int16_t *from, uint32_t width, uint32_t bytes, uint8_t *low, uint8_t *high) {
    if (bytes == 4U) {
        split_row_by(from, width, 4U, low, high);
    } else {
        split_row_by(from, width, 3U, low, high);
    }
}
#endif

/* Samples on their way from the lanes to the ink. */
typedef struct lane_passage {
    int16_t *samples; /* room for the rows of a turn, those of each lane together */
    size_t stride; /* numbers from one row to the next */
    uint32_t lanes; /* of a turn */
    uint32_t rows;
} lane_passage;

static void split_rows(const tit_read_frame *sheet, const tit_lane_target *t, tit_area to) {
    const size_t stride = tit_ink_stride(sheet);
    const size_t bytes = (size_t)to.width * sheet->ink_bytes;
#if TIT_X86
    const bool has_avx2 = tit_cpu_has_avx2();
#endif
    for (uint32_t y = 0; y < to.height; ++y) {
        const int16_t *from = t->mixed + (ptrdiff_t)y * t->mixed_stride;
        uint8_t *low = tit_ink_at(sheet, to.left, to.top + y);
        /* Rows of a group are too short for the processor to see what comes next. */
        const bool is_low = to.top + y + ROWS_AHEAD >= sheet->header.height;
        const uint8_t *later = is_low ? low : tit_ink_at(sheet, to.left, to.top + y + ROWS_AHEAD);
        for (size_t i = 0; i < bytes; i += CACHE_LINE) {
            __builtin_prefetch(later + i, 1);
            __builtin_prefetch(later + stride + i, 1);
        }
#if TIT_X86
        if (has_avx2) {
            split_row_avx2(from, to.width, sheet->ink_bytes, low, low + stride);
            continue;
        }
#endif
        split_row(from, to.width, sheet->ink_bytes, low, low + stride);
    }
}

/* Stores the rows of a turn that begins at a lane and a row, and splits them. Lanes that do not fit are marked. */
static void pass_rows(const tit_frame_context *context, const tit_read_frame *sheet, tit_lane_batch *b,
                      const lane_passage *p, uint32_t first, uint32_t top) {
    tit_lane_target targets[TIT_MOST_LANES] = {0};
    tit_area places[TIT_MOST_LANES] = {0};
    tit_lane_batch turn = *b;
    const bool is_direct = b->tints == NULL && b->pairs == NULL; /* samples stand there row by row */
    if (is_direct) {
        turn.samples += top * turn.row;
        turn.height = (turn.height - top < p->rows) ? turn.height - top : p->rows;
    }
    for (uint32_t i = 0; i < b->count; ++i) {
        tit_area a = tit_area_of_group(&sheet->header, b->groups[i]);
        const uint32_t left = (a.height > top) ? a.height - top : 0U;
        targets[i].mixed = p->samples; /* tells the kind also where nothing is stored */
        turn.done[i] = b->done[i] && i >= first && i - first < p->lanes && left > 0U;
        if (!turn.done[i]) {
            continue;
        }
        a.top += top;
        a.height = (left < p->rows) ? left : p->rows;
        places[i] = a;
        targets[i] = (tit_lane_target){
            .mixed = p->samples + (i - first) * p->rows * p->stride,
            .mixed_stride = (ptrdiff_t)p->stride,
            .part = {.top = is_direct ? 0U : top, .width = a.width, .height = a.height},
        };
        memcpy(targets[i].planes, sheet->ink_planes, sizeof targets[i].planes);
    }
    const tit_lane_batch before = turn;
    tit_lanes_store(&turn, tit_plane_count(&context->kinds), targets);
    for (uint32_t i = 0; i < b->count; ++i) {
        if (turn.done[i]) {
            split_rows(sheet, &targets[i], places[i]);
        } else if (before.done[i]) {
            b->done[i] = false;
        }
    }
}

/* Brings what the lanes have read to the sheet, in turns that are small enough for the cache where that is possible. */
static titellus_status store_batch(const tit_frame_context *context, const tit_read_frame *sheet, tit_lane_batch *b) {
    lane_passage p = {.lanes = 1U, .rows = LANE_ROWS};
    uint32_t width = 0;
    uint32_t height = 0;
    bool share_colours = true;
    for (uint32_t i = 0; i < b->count; ++i) {
        const tit_area a = tit_area_of_group(&sheet->header, b->groups[i]);
        width = (a.width > width) ? a.width : width;
        height = (a.height > height) ? a.height : height;
        share_colours = share_colours && b->colours[i].own == NULL && b->colours[i].places == NULL;
    }
    if (b->pairs != NULL) { /* these can be stored only once */
        p.lanes = b->count;
        p.rows = height;
    } else if (b->tints == NULL || share_colours) {
        p.lanes = b->count;
        p.rows = (b->tints == NULL) ? BATCH_ROWS : SHARED_ROWS;
    }
    p.rows = (p.rows < height) ? p.rows : height;
    p.stride = (size_t)width * PLACES;
    p.samples = tit_guard_alloc(context->guard, (size_t)p.lanes * p.rows, p.stride * sizeof *p.samples);
    if (p.samples == NULL) {
        return tit_guard_status(context->guard);
    }
    for (uint32_t first = 0; first < b->count; first += p.lanes) {
        for (uint32_t top = 0; top < height; top += p.rows) {
            pass_rows(context, sheet, b, &p, first, top);
        }
    }
    tit_guard_free(context->guard, p.samples);
    return TITELLUS_OK;
}

titellus_status tit_sheet_read(const tit_frame_context *context, tit_read_frame *sheet, const uint32_t *groups,
                               uint32_t count) {
    tit_lane_batch b = {.count = count};
    titellus_status status = TITELLUS_OK;
    if (sheet->lanes != NULL && tit_lane_plan_suits(sheet->lanes, count)) {
        memcpy(b.groups, groups, count * sizeof *groups);
        status = tit_lanes_read(context, sheet, sheet->lanes, &b);
        if (status == TITELLUS_OK) {
            status = store_batch(context, sheet, &b);
        }
        tit_lanes_close(context->guard, &b);
    }
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (b.done[i]) {
            sheet->mixes[groups[i]] = TIT_MIX_DONE;
        } else {
            status = read_group(context, sheet, groups[i]);
        }
    }
    return status;
}

bool tit_sheet_has(const tit_read_frame *sheet, uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    const uint32_t log_dim = (uint32_t)__builtin_ctz(sheet->header.group_dim);
    if (sheet->mixes == NULL) {
        return false;
    }
    for (uint32_t y = top >> log_dim; y <= (top + height - 1U) >> log_dim; ++y) {
        for (uint32_t x = left >> log_dim; x <= (left + width - 1U) >> log_dim; ++x) {
            if (sheet->mixes[(size_t)y * sheet->header.columns + x] != TIT_MIX_DONE) {
                return false;
            }
        }
    }
    return true;
}
