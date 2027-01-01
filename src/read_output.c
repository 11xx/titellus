#include "read_output.h"

#include <string.h>

#include "cpu.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

/* How the coded picture is turned to be shown: first mirrored along its diagonal, then in the shown directions. */
typedef struct turn {
    bool swap;
    bool flip_x;
    bool flip_y;
} turn;

static turn turn_of(uint32_t orientation) {
    static const turn turns[8] = {
        {false, false, false}, {false, true, false}, {false, true, true}, {false, false, true},
        {true, false, false},  {true, true, false},  {true, true, true},  {true, false, true},
    };
    return turns[orientation - 1U];
}

void tit_output_size(const tit_picture_header *picture, uint32_t *width, uint32_t *height) {
    const bool swap = turn_of(picture->orientation).swap;
    *width = swap ? picture->height : picture->width;
    *height = swap ? picture->width : picture->height;
}

tit_output tit_output_open(const tit_picture_header *picture, titellus_rectangle rectangle, titellus_layout layout,
                           uint8_t *pixels, size_t stride) {
    const turn t = turn_of(picture->orientation);
    uint32_t width;
    uint32_t height;
    tit_output_size(picture, &width, &height);
    const uint32_t left = t.flip_x ? width - rectangle.left - rectangle.width : rectangle.left;
    const uint32_t top = t.flip_y ? height - rectangle.top - rectangle.height : rectangle.top;
    const ptrdiff_t bytes = (ptrdiff_t)tit_layout_bytes(layout);
    const ptrdiff_t along = t.flip_x ? -bytes : bytes;
    const ptrdiff_t down = t.flip_y ? -(ptrdiff_t)stride : (ptrdiff_t)stride;
    tit_output out = {
        .origin = pixels,
        .step_x = t.swap ? down : along,
        .step_y = t.swap ? along : down,
        .layout = layout,
        .area = {.left = t.swap ? top : left,
                 .top = t.swap ? left : top,
                 .width = t.swap ? rectangle.height : rectangle.width,
                 .height = t.swap ? rectangle.width : rectangle.height},
        .colours = picture->colours,
        .colour_scale = 255 / ((1 << picture->depth) - 1),
        .most = (picture->depth > 8U) ? (1 << picture->depth) - 1 : 255,
        .alpha = TIT_NO_ALPHA,
        .alpha_scale = 1,
    };
    out.origin += t.flip_x ? (ptrdiff_t)(rectangle.width - 1U) * bytes : 0;
    out.origin += t.flip_y ? (ptrdiff_t)(rectangle.height - 1U) * (ptrdiff_t)stride : 0;
    if (picture->alpha != TIT_NO_ALPHA && tit_layout_has_alpha(layout)) {
        out.alpha = (int32_t)picture->colours + picture->alpha;
        out.alpha_scale = out.most / ((1 << picture->extra_depths[picture->alpha]) - 1);
    }
    return out;
}

/* What a sample shows is kept between 0 and the largest one. */
static inline uint8_t to_byte(int32_t sample, int32_t scale) {
    const int32_t most = 255 / scale;
    return (uint8_t)(((sample < 0) ? 0 : (sample > most) ? most : sample) * scale);
}

typedef struct sample_row {
    const int32_t *red;
    const int32_t *green;
    const int32_t *blue;
    const int32_t *alpha; /* or null */
} sample_row;

static inline int32_t keep_between(int32_t sample, int32_t most) {
    return (sample < 0) ? 0 : (sample > most) ? most : sample;
}

/* The samples of one place in a pixel. from is null for a missing alpha. */
static void write_samples(const tit_output *o, const int32_t *from, int32_t scale, uint8_t *to, uint32_t width) {
    const int32_t most = o->most / scale;
    const bool is_wide = tit_layout_is_wide(o->layout);
    for (uint32_t x = 0; x < width; ++x, to += o->step_x) {
        const int32_t sample = (from != NULL) ? keep_between(from[x], most) * scale : o->most;
        if (is_wide) {
            const uint16_t whole = (uint16_t)sample;
            memcpy(to, &whole, sizeof whole);
        } else {
            *to = (uint8_t)((o->most == 255) ? sample : (sample * 255 + o->most / 2) / o->most);
        }
    }
}

#if TIT_VECTORS
enum { LANES = 8 };

/* Eight samples of a channel as the layout has them. from is null for a missing alpha. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i load_shown(const int32_t *from, int32_t scale,
                                                                         int32_t most) {
    if (from == NULL) {
        return _mm256_set1_epi32(most);
    }
    const __m256i samples = _mm256_loadu_si256((const __m256i *)(const void *)from);
    const __m256i kept = _mm256_min_epi32(_mm256_max_epi32(samples, _mm256_setzero_si256()), _mm256_set1_epi32(most));
    return (scale == 1) ? kept : _mm256_mullo_epi32(kept, _mm256_set1_epi32(scale));
}

/* Whether whole vectors serve: for grey of 8 bits, and samples of 16 bits, in pixels that lie from left to right. */
static bool takes_vectors(const tit_output *o) {
    const bool is_byte = o->layout == TITELLUS_GREY && o->most == UINT8_MAX;
    return (is_byte || tit_layout_is_wide(o->layout)) && o->step_x == (ptrdiff_t)tit_layout_bytes(o->layout) &&
           tit_cpu_has_vectors();
}

/* Writes the first pixels of a row in whole vectors, never beyond the row, and returns how many. */
TIT_AVX2 static uint32_t write_fast(const tit_output *o, const int32_t *const channels[4], uint8_t *to,
                                    uint32_t width) {
    const int32_t scale = (o->colour_scale > 0) ? o->colour_scale : 1;
    const uint32_t bytes = tit_layout_bytes(o->layout);
    const uint32_t more = (bytes == 6U) ? 1U : 0U; /* pixels that are written before their time */
    const __m256i closed = _mm256_setr_epi8(0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, -1, -1, -1, -1, 0, 1, 2, 3, 4, 5, 8,
                                            9, 10, 11, 12, 13, -1, -1, -1, -1);
    uint32_t x = 0;
    for (; x + LANES + more <= width; x += LANES) {
        uint8_t *at = to + (size_t)x * bytes;
        const __m256i first = load_shown(channels[0] + x, scale, o->most / scale);
        if (bytes <= 2U) {
            const __m256i halves = _mm256_permute4x64_epi64(_mm256_packus_epi32(first, first), 0xD8);
            const __m128i eight = _mm256_castsi256_si128(halves);
            if (bytes == 1U) {
                _mm_storel_epi64((__m128i *)(void *)at, _mm_packus_epi16(eight, eight));
            } else {
                _mm_storeu_si128((__m128i *)(void *)at, eight);
            }
            continue;
        }
        const int32_t *alpha = (channels[3] != NULL) ? channels[3] + x : NULL;
        const int32_t alpha_scale = (alpha != NULL) ? o->alpha_scale : 1;
        const __m256i last = _mm256_slli_epi32(load_shown(alpha, alpha_scale, o->most / alpha_scale), 16);
        if (bytes == 4U) {
            _mm256_storeu_si256((__m256i *)(void *)at, _mm256_or_si256(first, last));
            continue;
        }
        const __m256i second = _mm256_slli_epi32(load_shown(channels[1] + x, scale, o->most / scale), 16);
        const __m256i third = load_shown(channels[2] + x, scale, o->most / scale);
        const __m256i front = _mm256_or_si256(first, second);
        const __m256i back = _mm256_or_si256(third, last);
        __m256i low = _mm256_unpacklo_epi32(front, back); /* pixels 0, 1, 4 and 5 */
        __m256i high = _mm256_unpackhi_epi32(front, back);
        if (bytes == 8U) {
            _mm256_storeu_si256((__m256i *)(void *)at, _mm256_permute2x128_si256(low, high, 0x20));
            _mm256_storeu_si256((__m256i *)(void *)(at + 32U), _mm256_permute2x128_si256(low, high, 0x31));
            continue;
        }
        low = _mm256_shuffle_epi8(low, closed);
        high = _mm256_shuffle_epi8(high, closed);
        _mm_storeu_si128((__m128i *)(void *)at, _mm256_castsi256_si128(low));
        _mm_storeu_si128((__m128i *)(void *)(at + 12U), _mm256_castsi256_si128(high));
        _mm_storeu_si128((__m128i *)(void *)(at + 24U), _mm256_extracti128_si256(low, 1));
        _mm_storeu_si128((__m128i *)(void *)(at + 36U), _mm256_extracti128_si256(high, 1));
    }
    return x;
}
#endif

/* A row of any layout, of any depth. */
static void write_any_row(const tit_output *o, const sample_row *row, uint8_t *to, uint32_t width) {
    const uint32_t bytes = tit_layout_is_wide(o->layout) ? 2U : 1U;
    const uint32_t samples = tit_layout_bytes(o->layout) / bytes;
    const int32_t scale = (o->colour_scale > 0) ? o->colour_scale : 1;
    const bool is_bgr = tit_layout_is_swapped(o->layout);
    const bool is_grey = tit_layout_is_grey(o->layout);
    const int32_t *const channels[4] = {is_bgr ? row->blue : row->red, row->green, is_bgr ? row->red : row->blue,
                                        row->alpha};
    uint32_t done = 0;
#if TIT_VECTORS
    if (takes_vectors(o)) {
        done = write_fast(o, channels, to, width);
    }
#endif
    for (uint32_t i = 0; i < samples && done < width; ++i) {
        const bool is_alpha = i == (is_grey ? 1U : 3U);
        const int32_t *from = channels[is_alpha ? 3U : i];
        write_samples(o, (from != NULL) ? from + done : NULL, is_alpha ? o->alpha_scale : scale,
                      to + (ptrdiff_t)done * o->step_x + i * bytes, width - done);
    }
}

static void write_row(const tit_output *o, const sample_row *row, uint8_t *to, uint32_t width) {
    const bool is_bgr = tit_layout_is_swapped(o->layout);
    const int32_t *first = is_bgr ? row->blue : row->red;
    const int32_t *third = is_bgr ? row->red : row->blue;
    for (uint32_t x = 0; x < width; ++x) {
        uint8_t *pixel = to + (ptrdiff_t)x * o->step_x;
        pixel[0] = to_byte(first[x], o->colour_scale);
        pixel[1] = to_byte(row->green[x], o->colour_scale);
        pixel[2] = to_byte(third[x], o->colour_scale);
        if (tit_layout_bytes(o->layout) == 4U) {
            pixel[3] = (row->alpha != NULL) ? to_byte(row->alpha[x], o->alpha_scale) : 255U;
        }
    }
}

void tit_output_write(const tit_output *output, const tit_plane *planes, uint32_t from_left, uint32_t from_top,
                      tit_area area) {
    uint8_t *to = output->origin + (ptrdiff_t)(area.left - output->area.left) * output->step_x +
                  (ptrdiff_t)(area.top - output->area.top) * output->step_y;
    const tit_plane *green = &planes[(output->colours == 3U) ? 1U : 0U];
    const tit_plane *blue = &planes[(output->colours == 3U) ? 2U : 0U];
    for (uint32_t y = 0; y < area.height; ++y) {
        const size_t at = from_top + y;
        const sample_row row = {
            .red = planes[0].data + at * planes[0].stride + from_left,
            .green = green->data + at * green->stride + from_left,
            .blue = blue->data + at * blue->stride + from_left,
            .alpha = (output->alpha == TIT_NO_ALPHA)
                         ? NULL
                         : planes[output->alpha].data + at * planes[output->alpha].stride + from_left,
        };
        uint8_t *line = to + (ptrdiff_t)y * output->step_y;
        if (output->colour_scale > 0 && tit_layout_is_usual(output->layout)) {
            write_row(output, &row, line, area.width);
        } else {
            write_any_row(output, &row, line, area.width);
        }
    }
}
