#include "read_direct.h"

#include "cpu.h"
#include "read_sheet.h"
#include "read_slopes.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    LANES = 4, /* of a mixed pixel */
};

/* The bytes of pixels in the order of a layout: numbers of planes, of which the fourth one is alpha. */
static void order_planes(const tit_plane_kinds *k, const tit_output *o, int32_t *planes) {
    const bool is_bgr = tit_layout_is_swapped(o->layout);
    for (int32_t i = 0; i < 3; ++i) {
        planes[i] = (k->colours == 1U) ? 0 : is_bgr ? 2 - i : i;
    }
    planes[3] = o->alpha;
}

static bool is_simple(uint8_t mode) {
    return mode == TIT_BLEND_REPLACE || mode == TIT_BLEND_ADD || mode == TIT_BLEND_KEEP;
}

/* Only planes that are seen matter, since simple modes mix each plane with itself alone. */
static bool are_patches_simple(const tit_plane_kinds *k, const tit_read_frame *frame, int32_t alpha) {
    const tit_patches *p = &frame->patches;
    for (uint32_t i = 0; i < p->blend_count; i += k->extras + 1U) {
        if (!is_simple(p->blends[i].mode) ||
            (alpha != TIT_NO_ALPHA && !is_simple(p->blends[i + (uint32_t)alpha - k->colours + 1U].mode))) {
            return false;
        }
    }
    return true;
}

/* False when a colour lies outside of what 8 bits show. */
static bool fill_colours(tit_direct *d) {
    const tit_plane *palette = &d->frame->shared.planes[0];
    for (uint32_t i = 0; i < d->count; ++i) {
        uint8_t pixel[LANES];
        for (uint32_t k = 0; k < LANES; ++k) {
            const int32_t plane = d->planes[k];
            const int32_t none = d->is_added ? 0 : 255;
            const int32_t v = (plane == TIT_NO_ALPHA) ? none : palette->data[(size_t)plane * palette->stride + i];
            if (v < 0 || v > 255) {
                return false;
            }
            pixel[k] = (uint8_t)v;
        }
        memcpy(&d->colours[i], pixel, sizeof pixel);
    }
    d->colours[d->count] = 0U;
    return true;
}

/* Rows that lie in memory from left to right, of 8 bits a sample. Others go the general way. */
static bool is_plain(const tit_output *o) {
    return o->colour_scale == 1 && tit_layout_is_usual(o->layout) &&
           (o->alpha == TIT_NO_ALPHA || o->alpha_scale == 1) && o->step_x == (ptrdiff_t)tit_layout_bytes(o->layout);
}

titellus_status tit_direct_open(const tit_frame_context *context, tit_read_frame *frames, uint32_t index,
                                const tit_output *output, bool is_added, tit_direct *direct) {
    tit_direct d = {
        .context = context,
        .frames = frames,
        .frame = &frames[index],
        .output = output,
        .is_added = is_added,
    };
    const tit_plane_kinds *k = &context->kinds;
    order_planes(k, output, d.planes);
    d.has_avx2 = tit_cpu_has_vectors();
    if (d.frame->slopes != NULL && d.frame->patches.count == 0U && !is_added) {
        d.usable = true;
    } else if (is_plain(output) && d.frame->lanes != NULL && d.frame->patches.count == 0U && !is_added) {
        d.usable = true;
    } else if (is_plain(output) && tit_frame_is_indexed(context, d.frame) &&
               are_patches_simple(k, d.frame, output->alpha)) {
        d.count = d.frame->shared.planes[0].width;
        d.colours = tit_guard_alloc(context->guard, (size_t)d.count + 1U, sizeof *d.colours);
        if (d.colours == NULL) {
            return tit_guard_status(context->guard);
        }
        d.usable = fill_colours(&d);
    }
    *direct = d;
    return TITELLUS_OK;
}

void tit_direct_close(tit_direct *direct) {
    if (direct->colours != NULL) {
        tit_guard_free(direct->context->guard, direct->colours);
        direct->colours = NULL;
    }
}

/* These give false when a number lies outside of the palette. */
static inline __attribute__((always_inline)) bool put_colours_of(const tit_direct *d, const int32_t *numbers,
                                                                 uint32_t width, uint32_t bytes, uint8_t *to) {
    uint32_t outside = 0;
    for (uint32_t x = 0; x < width; ++x, to += bytes) {
        const uint32_t n = (uint32_t)numbers[x];
        outside |= (n >= d->count) ? 1U : 0U;
        memcpy(to, &d->colours[(n < d->count) ? n : d->count], bytes);
    }
    return outside == 0U;
}

static bool put_colours(const tit_direct *d, const int32_t *numbers, uint32_t width, uint8_t *to) {
    return (d->output->step_x == 4) ? put_colours_of(d, numbers, width, 4U, to)
                                    : put_colours_of(d, numbers, width, 3U, to);
}

#if TIT_VECTORS
/* The first three bytes of each of four pixels, and back. */
TIT_AVX2 static inline __m128i close_up(__m128i pixels) {
    return _mm_shuffle_epi8(pixels, _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1));
}

TIT_AVX2 static inline void store_pixels(uint8_t *to, uint32_t bytes, __m128i pixels) {
    if (bytes == 4U) {
        _mm_storeu_si128((__m128i *)(void *)to, pixels);
        return;
    }
    const __m128i closed = close_up(pixels);
    const int32_t last = _mm_extract_epi32(closed, 2);
    _mm_storel_epi64((__m128i *)(void *)to, closed);
    memcpy(to + 8U, &last, sizeof last);
}

TIT_AVX2 static bool put_colours_avx2(const tit_direct *d, const int32_t *numbers, uint32_t width, uint8_t *to) {
    const __m256i last = _mm256_set1_epi32((int32_t)d->count);
    const uint32_t bytes = (uint32_t)d->output->step_x;
    __m256i largest = _mm256_setzero_si256();
    uint32_t x = 0;
    for (; x + 8U <= width; x += 8U) {
        const __m256i n = _mm256_loadu_si256((const __m256i *)(const void *)(numbers + x));
        const __m256i safe = _mm256_min_epu32(n, last);
        largest = _mm256_max_epu32(largest, safe);
        const __m256i pixels = _mm256_i32gather_epi32((const int *)(const void *)d->colours, safe, 4);
        store_pixels(to + (size_t)x * bytes, bytes, _mm256_castsi256_si128(pixels));
        store_pixels(to + (size_t)(x + LANES) * bytes, bytes, _mm256_extracti128_si256(pixels, 1));
    }
    const bool inside = _mm256_movemask_epi8(_mm256_cmpeq_epi32(largest, last)) == 0;
    return put_colours(d, numbers + x, width - x, to + (size_t)x * bytes) && inside;
}
#endif

bool tit_direct_put_colours(const tit_direct *direct, const int32_t *numbers, uint32_t width, uint8_t *to) {
#if TIT_VECTORS
    if (direct->has_avx2) {
        return put_colours_avx2(direct, numbers, width, to);
    }
#endif
    return put_colours(direct, numbers, width, to);
}

/* What a patch does to bytes: with how many, where from, and how. */
typedef struct mix {
    const uint8_t *low;
    size_t high; /* bytes from the low ones of a row to its high ones, and from there to the next row */
    uint8_t *to;
    ptrdiff_t to_stride;
    uint32_t count; /* bytes of a row */
    uint32_t room; /* bytes of a row that may be written, if that leaves those behind count as they are */
    uint32_t source_room; /* bytes of a row that may be read; another thread may be writing those behind them */
    uint32_t height;
    uint32_t pixel_bytes;
    uint8_t mode; /* of the colours */
    uint8_t alpha_mode;
} mix;

/* These give false when a sum lies outside of what 8 bits show. */
static bool put_mix(const mix *m) {
    uint32_t outside = 0;
    for (uint32_t y = 0; y < m->height; ++y) {
        const uint8_t *low = m->low + (size_t)2U * y * m->high;
        const uint8_t *high = low + m->high;
        uint8_t *to = m->to + (ptrdiff_t)y * m->to_stride;
        for (uint32_t i = 0; i < m->count; ++i) {
            const uint8_t mode = (i % m->pixel_bytes == 3U) ? m->alpha_mode : m->mode;
            if (mode != TIT_BLEND_KEEP) {
                /* Wrapped around in 16 bits, which holds true where a sum fits into 8. */
                const uint32_t v = low[i] + ((uint32_t)high[i] << 8U) + ((mode == TIT_BLEND_ADD) ? to[i] : 0U);
                outside |= v & UINT16_MAX & ~(uint32_t)UINT8_MAX;
                to[i] = (uint8_t)(v & UINT8_MAX);
            }
        }
    }
    return outside == 0U;
}

#if TIT_VECTORS
/* Adds to bytes, or replaces them, where wanted has bits. What is outside of 8 bits leaves bits in outside. */
TIT_AVX2 static inline __m256i mix_bytes(__m256i old, __m256i low, __m256i high, __m256i wanted, bool adds,
                                         __m256i *outside) {
    low = _mm256_and_si256(low, wanted);
    high = _mm256_and_si256(high, wanted);
    if (!adds) {
        *outside = _mm256_or_si256(*outside, high);
        return _mm256_or_si256(_mm256_andnot_si256(wanted, old), low);
    }
    /* A sum that is less than a part of it was carried over, which the high byte has to take back. */
    const __m256i sum = _mm256_add_epi8(old, low);
    const __m256i is_whole = _mm256_cmpeq_epi8(_mm256_max_epu8(sum, old), sum);
    const __m256i carry = _mm256_xor_si256(is_whole, _mm256_set1_epi8(-1));
    *outside = _mm256_or_si256(*outside, _mm256_xor_si256(high, carry));
    return sum;
}

/* wanted tells which bytes of a pixel of 4 change. */
TIT_AVX2 static inline __attribute__((always_inline)) bool put_mix_with(const mix *patch, uint32_t wanted, bool adds) {
    enum { STEP = 32 };
    static const uint8_t ends[2 * STEP] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
                                           255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
                                           255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    const mix copy_of_patch = *patch; /* so that nothing is loaded again after each byte that is written */
    const mix *m = &copy_of_patch;
    const uint32_t whole = m->count - m->count % STEP;
    const __m256i all = _mm256_set1_epi32((int32_t)wanted);
    const __m256i end =
        _mm256_and_si256(all, _mm256_loadu_si256((const __m256i *)(const void *)(ends + STEP - m->count % STEP)));
    const bool is_source_near = whole + STEP > m->source_room;
    const bool is_near = whole + STEP > m->room; /* to the end of what may be written */
    __m256i outside = _mm256_setzero_si256();
    for (uint32_t y = 0; y < m->height; ++y) {
        const uint8_t *low = m->low + (size_t)2U * y * m->high;
        const uint8_t *high = low + m->high;
        uint8_t *to = m->to + (ptrdiff_t)y * m->to_stride;
        for (uint32_t i = 0; i < whole; i += STEP) {
            const __m256i old = _mm256_loadu_si256((const __m256i *)(const void *)(to + i));
            const __m256i new =
                mix_bytes(old, _mm256_loadu_si256((const __m256i *)(const void *)(low + i)),
                          _mm256_loadu_si256((const __m256i *)(const void *)(high + i)), all, adds, &outside);
            _mm256_storeu_si256((__m256i *)(void *)(to + i), new);
        }
        if (whole == m->count) {
            continue;
        }
        const uint8_t *last_low = low + whole;
        const uint8_t *last_high = high + whole;
        uint8_t last[2][STEP];
        if (is_source_near) {
            memset(last, 0, sizeof last);
            last_low = memcpy(last[0], last_low, m->count - whole);
            last_high = memcpy(last[1], last_high, m->count - whole);
        }
        uint8_t copy[STEP] = {0};
        uint8_t *place = is_near ? copy : to + whole;
        if (is_near) {
            memcpy(copy, to + whole, m->count - whole);
        }
        const __m256i old = _mm256_loadu_si256((const __m256i *)(const void *)place);
        const __m256i new =
            mix_bytes(old, _mm256_loadu_si256((const __m256i *)(const void *)last_low),
                      _mm256_loadu_si256((const __m256i *)(const void *)last_high), end, adds, &outside);
        _mm256_storeu_si256((__m256i *)(void *)place, new);
        if (is_near) {
            memcpy(to + whole, copy, m->count - whole);
        }
    }
    return _mm256_testz_si256(outside, outside) != 0;
}

TIT_AVX2 static bool add_mix_avx2(const mix *m, uint32_t wanted) {
    return put_mix_with(m, wanted, true);
}

TIT_AVX2 static bool replace_mix_avx2(const mix *m, uint32_t wanted) {
    return put_mix_with(m, wanted, false);
}
#endif

/* The first column behind the group that a column is in. */
static uint32_t end_of_group(const tit_frame_header *f, uint32_t column) {
    const uint32_t end = (column / f->group_dim + 1U) * f->group_dim;
    return (end < f->width) ? end : f->width;
}

bool tit_direct_put_patch(const tit_direct *d, const tit_patch *patch, tit_area area, uint8_t *origin) {
    const tit_patches *p = &d->frame->patches;
    const tit_patch_source *s = &p->sources[patch->source];
    const tit_area a = tit_patch_on(patch, s, area);
    const tit_read_frame *source = &d->frames[d->frame->slots[s->slot]];
    const uint32_t left = a.left - patch->left + s->left;
    const uint32_t top = a.top - patch->top + s->top;
    if (tit_area_is_empty(a)) {
        return true;
    }
    if (!tit_sheet_has(source, left, top, a.width, a.height)) {
        return false;
    }
    const tit_blend *blends = p->blends + patch->blends;
    const int32_t alpha = d->output->alpha;
    const uint32_t bytes = (uint32_t)d->output->step_x;
    const mix m = {
        .low = tit_ink_at(source, left, top),
        .high = tit_ink_stride(source),
        .to = origin + (ptrdiff_t)(a.top - area.top) * d->output->step_y +
              (ptrdiff_t)(a.left - area.left) * d->output->step_x,
        .to_stride = d->output->step_y,
        .count = a.width * bytes,
        .room = (area.left + area.width - a.left) * bytes,
        .source_room = (end_of_group(&source->header, left + a.width - 1U) - left) * bytes,
        .height = a.height,
        .pixel_bytes = bytes,
        .mode = blends[0].mode,
        .alpha_mode = (alpha == TIT_NO_ALPHA) ? (uint8_t)TIT_BLEND_KEEP
                                              : blends[(uint32_t)alpha - d->context->kinds.colours + 1U].mode,
    };
#if TIT_VECTORS
    const bool is_whole = bytes == 3U || m.alpha_mode == m.mode;
    if (d->has_avx2 && m.mode != TIT_BLEND_KEEP && (is_whole || m.alpha_mode == TIT_BLEND_KEEP)) {
        const uint32_t wanted = is_whole ? UINT32_MAX : UINT32_MAX >> 8U;
        return (m.mode == TIT_BLEND_ADD) ? add_mix_avx2(&m, wanted) : replace_mix_avx2(&m, wanted);
    }
#endif
    return put_mix(&m);
}

/* Adds the pixels of a row to those that are there. False when a sum lies outside of what 8 bits show. */
static bool add_bytes(const uint8_t *from, size_t count, uint8_t *to) {
    uint32_t outside = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t sum = (uint32_t)to[i] + from[i];
        outside |= sum;
        to[i] = (uint8_t)(sum & UINT8_MAX);
    }
    return outside <= UINT8_MAX;
}

#if TIT_VECTORS
TIT_AVX2 static bool add_bytes_avx2(const uint8_t *from, size_t count, uint8_t *to) {
    __m256i cut = _mm256_setzero_si256();
    size_t i = 0;
    for (; i + sizeof cut <= count; i += sizeof cut) {
        const __m256i old = _mm256_loadu_si256((const __m256i *)(const void *)(to + i));
        const __m256i more = _mm256_loadu_si256((const __m256i *)(const void *)(from + i));
        const __m256i sum = _mm256_add_epi8(old, more);
        cut = _mm256_or_si256(cut, _mm256_xor_si256(sum, _mm256_adds_epu8(old, more)));
        _mm256_storeu_si256((__m256i *)(void *)(to + i), sum);
    }
    return add_bytes(from + i, count - i, to + i) && _mm256_testz_si256(cut, cut) != 0;
}
#endif

bool tit_direct_add_row(const tit_direct *d, const uint8_t *from, size_t count, uint8_t *to) {
#if TIT_VECTORS
    if (d->has_avx2) {
        return add_bytes_avx2(from, count, to);
    }
#endif
    (void)d;
    return add_bytes(from, count, to);
}

static uint8_t *output_at(const tit_direct *d, tit_area part) {
    const tit_frame_header *f = &d->frame->header;
    const tit_output *o = d->output;
    return o->origin + ((int64_t)part.left + f->left - o->area.left) * o->step_x +
           ((int64_t)part.top + f->top - o->area.top) * o->step_y;
}

/* Writes a part of a group whose samples are finished, in any layout. */
static void write_samples(const tit_direct *d, const tit_modular *samples, uint32_t group, tit_area part) {
    const tit_frame_header *f = &d->frame->header;
    const tit_area whole = tit_area_of_group(f, group);
    tit_area to = part;
    to.left = (uint32_t)((int64_t)part.left + f->left);
    to.top = (uint32_t)((int64_t)part.top + f->top);
    tit_output_write(d->output, samples->planes, part.left - whole.left, part.top - whole.top, to);
}

/* What the lanes could not read comes out of the general way. */
static titellus_status draw_generally(const tit_direct *d, uint32_t group, tit_area part) {
    tit_modular samples;
    const titellus_status status = tit_frame_read_group(d->context, d->frame, group, &samples);
    if (status == TITELLUS_OK) {
        write_samples(d, &samples, group, part);
    }
    tit_modular_close(d->context->guard, &samples);
    return status;
}

/* Asks for the memory of what is drawn, which has to come before the first pixel. */
static void touch_parts(const tit_direct *d, const tit_area *parts, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t top = (uint32_t)((int64_t)parts[i].top + d->frame->header.top - d->output->area.top);
        tit_touch_rows(d->touch, top, top + parts[i].height);
    }
}

void tit_direct_aim(const tit_direct *direct, const uint32_t *groups, const tit_area *parts, uint32_t count,
                    tit_number_target *targets) {
    for (uint32_t i = 0; i < count; ++i) {
        const tit_area whole = tit_area_of_group(&direct->frame->header, groups[i]);
        targets[i] = (tit_number_target){
            .to = output_at(direct, parts[i]),
            .stride = direct->output->step_y,
            .pixel_bytes = (uint32_t)direct->output->step_x,
            .part = parts[i],
        };
        targets[i].part.left -= whole.left;
        targets[i].part.top -= whole.top;
    }
    touch_parts(direct, parts, count);
}

titellus_status tit_direct_finish(const tit_direct *direct, const uint32_t *groups, const tit_area *parts,
                                  uint32_t count, const bool *done) {
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (!done[i]) {
            status = draw_generally(direct, groups[i], parts[i]);
        }
    }
    return status;
}

static titellus_status draw_by_slopes(const tit_direct *d, const uint32_t *groups, const tit_area *parts,
                                      uint32_t count) {
    tit_modular samples[TIT_SLOPE_GROUPS];
    bool done[TIT_SLOPE_GROUPS];
    titellus_status status = tit_slope_lanes_read(d->context, d->frame, groups, count, samples, done);
    if (status == TITELLUS_OK) {
        touch_parts(d, parts, count);
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (status == TITELLUS_OK && done[i]) {
            write_samples(d, &samples[i], groups[i], parts[i]);
        }
        tit_modular_close(d->context->guard, &samples[i]);
        if (status == TITELLUS_OK && !done[i]) {
            status = draw_generally(d, groups[i], parts[i]);
        }
    }
    return status;
}

titellus_status tit_direct_draw_photo(const tit_direct *direct, const uint32_t *groups, const tit_area *parts,
                                      uint32_t count) {
    if (direct->frame->slopes != NULL) {
        return draw_by_slopes(direct, groups, parts, count);
    }
    tit_lane_batch b = {.count = count};
    memcpy(b.groups, groups, count * sizeof *groups);
    titellus_status status = tit_lanes_read(direct->context, direct->frame, direct->frame->lanes, &b);
    if (status == TITELLUS_OK) {
        status = tit_direct_store(direct, parts, &b);
    }
    tit_lanes_close(direct->context->guard, &b);
    return status;
}

titellus_status tit_direct_store(const tit_direct *direct, const tit_area *parts, tit_lane_batch *b) {
    tit_lane_target targets[TIT_MOST_LANES];
    for (uint32_t i = 0; i < b->count; ++i) {
        const tit_area whole = tit_area_of_group(&direct->frame->header, b->groups[i]);
        targets[i] = (tit_lane_target){
            .bytes = output_at(direct, parts[i]),
            .bytes_stride = direct->output->step_y,
            .pixel_bytes = (uint32_t)direct->output->step_x,
            .part = parts[i],
        };
        targets[i].part.left -= whole.left;
        targets[i].part.top -= whole.top;
        memcpy(targets[i].planes, direct->planes, sizeof targets[i].planes);
    }
    touch_parts(direct, parts, b->count);
    tit_lanes_store(b, tit_plane_count(&direct->context->kinds), targets);
    return tit_direct_finish(direct, b->groups, parts, b->count, b->done);
}
