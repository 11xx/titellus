#include "read_direct.h"

#include "cpu.h"
#include "read_sheet.h"

#if TIT_X86
#include <immintrin.h>
#endif

enum {
    LANES = 4, /* of a mixed pixel */
};

/* The bytes of pixels in the order of a layout: numbers of planes, of which the fourth one is alpha. */
static void order_planes(const tit_plane_kinds *k, const tit_output *o, int32_t *planes) {
    const bool is_bgr = o->layout == TITELLUS_BGRA || o->layout == TITELLUS_BGRX;
    for (int32_t i = 0; i < 3; ++i) {
        planes[i] = (k->colours == 1U) ? 0 : is_bgr ? 2 - i : i;
    }
    planes[3] = o->alpha;
}

/* Nothing may be replaced where the frame is to be added to another, as that is done first. */
static bool is_simple(uint8_t mode, bool may_replace) {
    return (mode == TIT_BLEND_REPLACE && may_replace) || mode == TIT_BLEND_ADD || mode == TIT_BLEND_KEEP;
}

/* Only planes that are seen matter, since simple modes mix each plane with itself alone. */
static bool are_patches_simple(const tit_plane_kinds *k, const tit_read_frame *frame, int32_t alpha) {
    const tit_patches *p = &frame->patches;
    const bool may_replace = frame->header.blends == NULL || frame->header.blends[0].mode == TIT_BLEND_REPLACE;
    for (uint32_t i = 0; i < p->blend_count; i += k->extras + 1U) {
        if (!is_simple(p->blends[i].mode, may_replace) ||
            (alpha != TIT_NO_ALPHA && !is_simple(p->blends[i + (uint32_t)alpha - k->colours + 1U].mode, may_replace))) {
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
            d->is_seen = d->is_seen || v != 0;
        }
        memcpy(&d->colours[i], pixel, sizeof pixel);
    }
    d->colours[d->count] = 0U;
    return true;
}

/* Turned pictures, those of fewer bits, and those with fractions in their patches go the general way. */
static bool is_plain(const tit_output *o) {
    return o->colour_scale == 1 && (o->alpha == TIT_NO_ALPHA || o->alpha_scale == 1) &&
           o->step_x == (ptrdiff_t)tit_layout_bytes(o->layout);
}

titellus_status tit_direct_open(const tit_frame_context *context, tit_read_frame *frames, uint32_t index,
                                const tit_output *output, bool is_added, tit_direct *direct) {
    tit_direct d = {
        .context = context,
        .frames = frames,
        .frame = &frames[index],
        .output = output,
        .is_added = is_added,
        .is_seen = !is_added,
    };
    const tit_plane_kinds *k = &context->kinds;
    order_planes(k, output, d.planes);
    d.has_avx2 = tit_cpu_has_avx2();
    if (is_plain(output) && d.frame->lanes != NULL && d.frame->patches.count == 0U && !is_added) {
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

#if TIT_X86
/* The first three bytes of each of four pixels, and back. */
TIT_AVX2 static inline __m128i close_up(__m128i pixels) {
    return _mm_shuffle_epi8(pixels, _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1));
}

TIT_AVX2 static inline __m128i spread_out(__m128i bytes) {
    return _mm_shuffle_epi8(bytes, _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1));
}

/* Four pixels of 3 or 4 bytes, and nothing behind them. */
TIT_AVX2 static inline __m128i load_pixels(const uint8_t *from, uint32_t bytes) {
    if (bytes == 4U) {
        return _mm_loadu_si128((const __m128i *)(const void *)from);
    }
    int32_t last;
    memcpy(&last, from + 8U, sizeof last);
    return spread_out(_mm_insert_epi32(_mm_loadl_epi64((const __m128i *)(const void *)from), last, 2));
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

/* What a patch does to pixels: with how many, where from, and how. */
typedef struct mix {
    const int16_t *from;
    size_t from_stride;
    uint8_t *to;
    ptrdiff_t to_stride;
    uint32_t width;
    uint32_t height;
    uint8_t mode; /* of the colours */
    uint8_t alpha_mode;
} mix;

/* These give false when a sum lies outside of what 8 bits show. */
static bool put_mix(const mix *m, uint32_t from_x, uint32_t bytes) {
    uint32_t outside = 0;
    for (uint32_t y = 0; y < m->height; ++y) {
        const int16_t *from = m->from + y * m->from_stride + (size_t)from_x * LANES;
        uint8_t *to = m->to + (ptrdiff_t)y * m->to_stride + (size_t)from_x * bytes;
        for (uint32_t x = from_x; x < m->width; ++x, from += LANES, to += bytes) {
            for (uint32_t k = 0; k < bytes; ++k) {
                const uint8_t mode = (k == 3U) ? m->alpha_mode : m->mode;
                const int32_t v = (mode == TIT_BLEND_ADD)    ? to[k] + from[k]
                                  : (mode == TIT_BLEND_KEEP) ? to[k]
                                                             : from[k];
                outside |= (uint32_t)v & ~(uint32_t)UINT8_MAX;
                to[k] = (uint8_t)((uint32_t)v & UINT8_MAX);
            }
        }
    }
    return outside == 0U;
}

#if TIT_X86
/* Adds to pixels of 3 or 4 bytes. Those left over are the last ones of four, of which the others get nothing more. */
TIT_AVX2 static inline __attribute__((always_inline)) bool add_mix_to(const mix *m, uint32_t bytes) {
    static const int16_t masks[8] = {0, 0, 0, 0, -1, -1, -1, -1}; /* read from a place on, a quarter for each pixel */
    const uint32_t rest = m->width % LANES;
    if (m->width < LANES) {
        return put_mix(m, 0U, bytes);
    }
    const __m128i starts = _mm_loadl_epi64((const __m128i *)(const void *)(masks + rest));
    const __m256i colours = _mm256_set1_epi64x((bytes == 4U) ? -1 : INT64_C(0x0000FFFFFFFFFFFF));
    const __m256i wanted = _mm256_and_si256(_mm256_cvtepi16_epi64(starts), colours);
    __m256i outside = _mm256_setzero_si256();
    for (uint32_t y = 0; y < m->height; ++y) {
        const int16_t *from = m->from + y * m->from_stride;
        uint8_t *to = m->to + (ptrdiff_t)y * m->to_stride;
        for (uint32_t x = 0; x < m->width; x += LANES) {
            const bool is_rest = x + LANES > m->width;
            const uint32_t at = is_rest ? m->width - LANES : x;
            uint8_t *place = to + (size_t)at * bytes;
            const __m256i old = _mm256_cvtepu8_epi16(load_pixels(place, bytes));
            const __m256i more = _mm256_loadu_si256((const __m256i *)(const void *)(from + (size_t)at * LANES));
            const __m256i sum = _mm256_adds_epi16(old, _mm256_and_si256(more, is_rest ? wanted : colours));
            store_pixels(place, bytes, _mm_packus_epi16(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1)));
            outside = _mm256_or_si256(outside, sum);
        }
    }
    return _mm256_testz_si256(outside, _mm256_set1_epi16((int16_t)~UINT8_MAX)) != 0;
}

TIT_AVX2 static bool add_mix_avx2(const mix *m) {
    return add_mix_to(m, 4U);
}

TIT_AVX2 static bool add_mix_closed_avx2(const mix *m) {
    return add_mix_to(m, 3U);
}
#endif

static tit_area area_of_patch(const tit_patches *p, const tit_patch *patch) {
    const tit_patch_source *s = &p->sources[patch->source];
    return (tit_area){.left = patch->left, .top = patch->top, .width = s->width, .height = s->height};
}

/* Puts the part of a patch that lies on a band of rows. */
static bool put_patch(const tit_direct_group *w, const tit_patch *patch, tit_area band) {
    const tit_direct *d = w->direct;
    const tit_patches *p = &d->frame->patches;
    const tit_patch_source *s = &p->sources[patch->source];
    const tit_area a = tit_area_meet(band, area_of_patch(p, patch));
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
        .from = source->mixed + ((size_t)top * source->header.width + left) * LANES,
        .from_stride = (size_t)source->header.width * LANES,
        .to = w->origin + (ptrdiff_t)(a.top - w->part.top) * d->output->step_y +
              (ptrdiff_t)(a.left - w->part.left) * d->output->step_x,
        .to_stride = d->output->step_y,
        .width = a.width,
        .height = a.height,
        .mode = blends[0].mode,
        .alpha_mode = (alpha == TIT_NO_ALPHA) ? (uint8_t)TIT_BLEND_KEEP
                                              : blends[(uint32_t)alpha - d->context->kinds.colours + 1U].mode,
    };
#if TIT_X86
    /* Without alpha, the fourth samples of the source are zero. */
    if (d->has_avx2 && m.mode == TIT_BLEND_ADD) {
        if (bytes == 3U) {
            return add_mix_closed_avx2(&m);
        }
        if (alpha == TIT_NO_ALPHA || m.alpha_mode == TIT_BLEND_ADD) {
            return add_mix_avx2(&m);
        }
    }
#endif
    return put_mix(&m, 0U, bytes);
}

/* Brings the pixels of the row up to date. False when a number lies outside of the palette. */
static bool renew_pixels(tit_direct_group *w, const int32_t *numbers) {
    const tit_direct *d = w->direct;
    uint8_t *to = w->pixels + (size_t)w->from * (size_t)d->output->step_x;
    const uint32_t width = w->to - w->from;
    numbers += w->from;
    w->from = w->part.width;
    w->to = 0U;
#if TIT_X86
    if (d->has_avx2) {
        return put_colours_avx2(d, numbers, width, to);
    }
#endif
    return put_colours(d, numbers, width, to);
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

#if TIT_X86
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

static bool add_row(const tit_direct *d, const uint8_t *from, size_t count, uint8_t *to) {
#if TIT_X86
    if (d->has_avx2) {
        return add_bytes_avx2(from, count, to);
    }
#endif
    (void)d;
    return add_bytes(from, count, to);
}

static void take_row(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to) {
    tit_direct_group *w = context;
    const tit_direct *d = w->direct;
    const uint32_t on_frame = w->top + y;
    const uint32_t left = w->part.left % d->frame->header.group_dim;
    from = (from > left) ? from - left : 0U;
    to = (to > left) ? to - left : 0U;
    to = (to < w->part.width) ? to : w->part.width;
    w->from = (from < w->from) ? from : w->from;
    w->to = (to > w->to) ? to : w->to;
    if (!w->fits || on_frame < w->part.top || on_frame >= w->part.top + w->part.height) {
        return;
    }
    const uint32_t at = on_frame - w->part.top;
    if (w->from < w->to) {
        w->fits = renew_pixels(w, row + left);
    }
    uint8_t *place = w->origin + (ptrdiff_t)at * d->output->step_y;
    const size_t bytes = (size_t)w->part.width * (size_t)d->output->step_x;
    if (d->is_added) {
        w->fits = add_row(d, w->pixels, bytes, place) && w->fits;
        return;
    }
    memcpy(place, w->pixels, bytes);
    if (w->puts_patches && ((at + 1U) % TIT_DIRECT_BAND == 0U || at + 1U == w->part.height)) {
        w->fits = w->fits && tit_direct_put_patches(w, at / TIT_DIRECT_BAND);
    }
}

bool tit_direct_put_patches(const tit_direct_group *g, uint32_t band) {
    const uint32_t top = band * TIT_DIRECT_BAND;
    const uint32_t rest = g->part.height - top;
    const tit_area area = {
        .left = g->part.left,
        .top = g->part.top + top,
        .width = g->part.width,
        .height = (rest < TIT_DIRECT_BAND) ? rest : TIT_DIRECT_BAND,
    };
    bool fits = true;
    for (uint32_t i = (g->first != NULL) ? g->first[band] : 0U; g->first != NULL && i < g->first[band + 1U] && fits;
         ++i) {
        fits = put_patch(g, &g->direct->frame->patches.items[g->patches[i]], area);
    }
    return fits;
}

/* Sorts the patches of a group to bands of rows, and counts them first. */
static titellus_status sort_to_bands(tit_direct_group *w, uint32_t group) {
    tit_guard *guard = w->direct->context->guard;
    const tit_patches *p = &w->direct->frame->patches;
    const uint32_t bands = tit_divide_up(w->part.height, TIT_DIRECT_BAND);
    w->first = tit_guard_calloc(guard, (size_t)bands + 2U, sizeof *w->first);
    if (w->first == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t round = 0; round < 2U; ++round) {
        uint64_t work = 0;
        for (uint32_t i = p->first[group]; i < p->first[group + 1U]; ++i) {
            const tit_area a = tit_area_meet(w->part, area_of_patch(p, &p->items[p->touching[i]]));
            if (tit_area_is_empty(a)) {
                continue;
            }
            work += (uint64_t)a.width * a.height;
            const uint32_t last = (a.top + a.height - 1U - w->part.top) / TIT_DIRECT_BAND;
            for (uint32_t b = (a.top - w->part.top) / TIT_DIRECT_BAND; b <= last; ++b) {
                if (round == 0U) {
                    w->first[b + 2U] += 1U;
                } else {
                    w->patches[w->first[b + 1U]++] = p->touching[i];
                }
            }
        }
        if (round == 1U) {
            break;
        }
        if (!tit_guard_spend(guard, work)) {
            return tit_guard_status(guard);
        }
        for (uint32_t b = 1; b < bands; ++b) {
            w->first[b + 1U] += w->first[b];
        }
        w->patches = tit_guard_alloc(guard, (size_t)w->first[bands] + w->first[bands + 1U] + 1U, sizeof *w->patches);
        if (w->patches == NULL) {
            return tit_guard_status(guard);
        }
    }
    return TITELLUS_OK;
}

static uint8_t *output_at(const tit_direct *d, tit_area part) {
    const tit_frame_header *f = &d->frame->header;
    const tit_output *o = d->output;
    return o->origin + ((int64_t)part.left + f->left - o->area.left) * o->step_x +
           ((int64_t)part.top + f->top - o->area.top) * o->step_y;
}

titellus_status tit_direct_open_group(const tit_direct *direct, uint32_t group, tit_area part, tit_direct_group *g) {
    tit_guard *guard = direct->context->guard;
    const tit_patches *p = &direct->frame->patches;
    *g = (tit_direct_group){
        .direct = direct,
        .group = group,
        .part = part,
        .top = tit_area_of_group(&direct->frame->header, group).top,
        .origin = output_at(direct, part),
        .pixels = tit_guard_alloc(guard, part.width, (size_t)direct->output->step_x),
        .from = part.width,
        .fits = true,
    };
    if (g->pixels == NULL) {
        return tit_guard_status(guard);
    }
    return (p->count > 0U && p->first[group + 1U] > p->first[group]) ? sort_to_bands(g, group) : TITELLUS_OK;
}

void tit_direct_close_group(tit_direct_group *g) {
    if (g->direct != NULL) {
        tit_guard *guard = g->direct->context->guard;
        tit_guard_free(guard, g->pixels);
        tit_guard_free(guard, g->first);
        tit_guard_free(guard, g->patches);
    }
}

titellus_status tit_direct_draw(tit_direct_group *g, bool with_patches, bool *done) {
    const tit_direct *d = g->direct;
    const tit_row_sink sink = {.take = take_row, .context = g};
    g->puts_patches = with_patches;
    const titellus_status status = tit_frame_read_indices(d->context, d->frame, g->group, &sink);
    *done = status == TITELLUS_OK && g->fits;
    return status;
}

/* What the lanes could not read comes out of the general way. */
static titellus_status draw_generally(const tit_direct *d, uint32_t group, tit_area part) {
    const tit_frame_header *f = &d->frame->header;
    const tit_area whole = tit_area_of_group(f, group);
    tit_modular samples;
    const titellus_status status = tit_frame_read_group(d->context, d->frame, group, &samples);
    if (status == TITELLUS_OK) {
        tit_area to = part;
        to.left = (uint32_t)((int64_t)part.left + f->left);
        to.top = (uint32_t)((int64_t)part.top + f->top);
        tit_output_write(d->output, samples.planes, part.left - whole.left, part.top - whole.top, to);
    }
    tit_modular_close(d->context->guard, &samples);
    return status;
}

titellus_status tit_direct_draw_photo(const tit_direct *direct, const uint32_t *groups, const tit_area *parts,
                                      uint32_t count) {
    tit_lane_batch b = {.count = count};
    tit_lane_target targets[TIT_MOST_LANES];
    memcpy(b.groups, groups, count * sizeof *groups);
    titellus_status status = tit_lanes_read(direct->context, direct->frame, direct->frame->lanes, &b);
    for (uint32_t i = 0; i < count; ++i) {
        const tit_area whole = tit_area_of_group(&direct->frame->header, groups[i]);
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
    if (status == TITELLUS_OK) {
        tit_lanes_store(&b, tit_plane_count(&direct->context->kinds), targets);
    }
    tit_lanes_close(direct->context->guard, &b);
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (!b.done[i]) {
            status = draw_generally(direct, groups[i], parts[i]);
        }
    }
    return status;
}
