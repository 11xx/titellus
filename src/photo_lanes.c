#include "photo_lanes.h"

#include "cpu.h"

#if TIT_X86

#include <immintrin.h>

/*
 * Lanes of 32 bits hold samples and errors in eighths. Errors of the parts go in pairs, 16 bits each, which suffice for
 * samples from -510 to 510 as tit_photo_weighting says. Its constants stand in this file as shifts.
 */
enum {
    LANES = TIT_PHOTO_STRIP,
    AT_ONCE = 16, /* pixels */
    LAG = 2, /* pixels between a row and the one above it */
    RAMP = LAG * (LANES - 1), /* steps until the last row begins */
    BLOCK = 8, /* steps whose samples are turned round together */
    PARTS = 4,
};

typedef struct lane_state {
    __m256i sample; /* one step ago */
    __m256i up; /* the row above, one step and two steps ago */
    __m256i up_before;
    __m256i up_right;
    __m256i error; /* one step ago */
    __m256i error_up;
    __m256i error_up_right;
    __m256i parts[2]; /* one step ago */
    __m256i parts_up_right[2];
    __m256i parts_here[2]; /* of the pixel above, with those of the pixel to the left added */
} lane_state;

typedef struct lane_rows {
    const int16_t *up; /* the rows above the first lane */
    const int16_t *above;
    const int16_t *errors_up;
    uint16_t *parts; /* read ahead of the first lane and written behind the last */
    int32_t width;
} lane_rows;

TIT_AVX2 static inline __m256i turn_lanes(__m256i v) {
    return _mm256_permutevar8x32_epi32(v, _mm256_setr_epi32(7, 0, 1, 2, 3, 4, 5, 6));
}

/* Moves every lane to the row below and puts a number of the row above the first lane in front. */
TIT_AVX2 static inline __m256i lower(__m256i v, int32_t first) {
    return _mm256_blend_epi32(turn_lanes(v), _mm256_castsi128_si256(_mm_cvtsi32_si128(first)), 1);
}

/* 2 to the power of 24 divided by numbers up to 64, rounded down. A float holds every quotient closely enough. */
TIT_AVX2 static inline __m256i divide(__m256i by) {
    return _mm256_cvttps_epi32(_mm256_div_ps(_mm256_set1_ps(16777216.0F), _mm256_cvtepi32_ps(by)));
}

/* The exponents of numbers, less that of the smallest that comes. */
TIT_AVX2 static inline __m256i logarithm_above(__m256i v, int32_t least) {
    const __m256i exponent = _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(v)), 23);
    return _mm256_sub_epi32(exponent, _mm256_set1_epi32(127 + least));
}

/* sizes only matter by their highest bits, which are those of the errors plus one, but at least that of 32. */
TIT_AVX2 static inline __m256i weights_of(__m256i errors, __m256i sizes) {
    const __m256i shift = logarithm_above(sizes, 5);
    const __m256i quotient = divide(_mm256_add_epi32(_mm256_srlv_epi32(errors, shift), _mm256_set1_epi32(1)));
    return _mm256_add_epi32(_mm256_srlv_epi32(_mm256_slli_epi32(quotient, 3), shift), _mm256_set1_epi32(4));
}

/* The mean of pairs of guesses with weights that follow from the sums of errors. */
TIT_AVX2 static inline __m256i weigh_lanes(const __m256i guesses[2], const __m256i errors[2]) {
    const __m256i low = _mm256_set1_epi32(0xFFFF);
    const __m256i one = _mm256_set1_epi16(1);
    const __m256i least = _mm256_set1_epi16(32);
    const __m256i sizes0 = _mm256_or_si256(_mm256_add_epi16(errors[0], one), least);
    const __m256i sizes1 = _mm256_or_si256(_mm256_add_epi16(errors[1], one), least);
    __m256i w0 = weights_of(_mm256_and_si256(errors[0], low), _mm256_and_si256(sizes0, low));
    __m256i w1 = weights_of(_mm256_srli_epi32(errors[0], 16), _mm256_srli_epi32(sizes0, 16));
    __m256i w2 = weights_of(_mm256_and_si256(errors[1], low), _mm256_and_si256(sizes1, low));
    __m256i w3 = weights_of(_mm256_srli_epi32(errors[1], 16), _mm256_srli_epi32(sizes1, 16));
    __m256i sum = _mm256_add_epi32(_mm256_add_epi32(w0, w1), _mm256_add_epi32(w2, w3));
    /* Without the second highest bit, a conversion cannot round up to the next power of two. */
    const __m256i shift = logarithm_above(_mm256_andnot_si256(_mm256_srli_epi32(sum, 1), sum), 4);
    w0 = _mm256_srlv_epi32(w0, shift);
    w1 = _mm256_srlv_epi32(w1, shift);
    w2 = _mm256_srlv_epi32(w2, shift);
    w3 = _mm256_srlv_epi32(w3, shift);
    const __m256i pair0 = _mm256_or_si256(w0, _mm256_slli_epi32(w1, 16));
    const __m256i pair1 = _mm256_or_si256(w2, _mm256_slli_epi32(w3, 16));
    sum = _mm256_madd_epi16(_mm256_add_epi16(pair0, pair1), one);
    __m256i total = _mm256_add_epi32(_mm256_madd_epi16(guesses[0], pair0), _mm256_madd_epi16(guesses[1], pair1));
    total = _mm256_add_epi32(total, _mm256_sub_epi32(_mm256_srli_epi32(sum, 1), _mm256_set1_epi32(1)));
    const __m256i quotient = divide(sum);
    const __m256i even = _mm256_mul_epi32(total, quotient);
    const __m256i odd = _mm256_mul_epi32(_mm256_srli_epi64(total, 32), _mm256_srli_epi64(quotient, 32));
    return _mm256_blend_epi32(_mm256_srli_epi64(even, 24), _mm256_slli_epi64(odd, 8), 0xAA);
}

TIT_AVX2 static inline __m256i pair(__m256i low, __m256i high) {
    return _mm256_blend_epi16(low, _mm256_slli_epi32(high, 16), 0xAA);
}

/*
 * One step of all lanes: lane i is at pixel step - 2i of its row. Lanes outside their rows compute anything. Returns
 * the errors of the weighted guess. at_edge has to be set while a lane is at either end of its row or before it.
 */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i step_lanes(lane_state *s, const lane_rows *r,
                                                                         int32_t step, __m256i sample, bool at_edge) {
    const __m256i x = _mm256_sub_epi32(_mm256_set1_epi32(step), _mm256_setr_epi32(0, 2, 4, 6, 8, 10, 12, 14));
    const __m256i is_first = _mm256_cmpeq_epi32(x, _mm256_setzero_si256());
    const __m256i is_last = _mm256_cmpeq_epi32(x, _mm256_set1_epi32(r->width - 1));

    const __m256i up = s->up_right;
    __m256i up_right = lower(s->sample, r->up[step + 1] * 8);
    const __m256i above = lower(s->up_before, r->above[step] * 8);
    __m256i left = s->sample;
    __m256i corner = s->up;
    const __m256i error_up = s->error_up_right;
    __m256i error_right = lower(s->error, r->errors_up[step + 1]);
    __m256i error_corner = s->error_up;
    const __m256i error_left = s->error;
    __m256i next_up_right = up_right;
    const __m256i next_error_right = error_right;
    if (at_edge) {
        left = _mm256_blendv_epi8(left, up, is_first);
        corner = _mm256_blendv_epi8(corner, up, is_first);
        up_right = _mm256_blendv_epi8(up_right, up, is_last);
        error_corner = _mm256_blendv_epi8(error_corner, error_up, is_first);
        error_right = _mm256_blendv_epi8(error_right, error_up, is_last);
    }

    const __m256i both = _mm256_add_epi32(error_up, error_left);
    const __m256i corners = _mm256_add_epi32(error_up, error_corner);
    const __m256i guess0 = _mm256_sub_epi32(_mm256_add_epi32(left, up_right), up);
    const __m256i guess1 = _mm256_sub_epi32(up, _mm256_srai_epi32(_mm256_add_epi32(both, error_right), 3));
    const __m256i guess2 = _mm256_sub_epi32(left, _mm256_srai_epi32(_mm256_add_epi32(error_left, corners), 3));
    const __m256i down = _mm256_sub_epi32(above, up);
    const __m256i across = _mm256_sub_epi32(corner, left);
    const __m256i slopes =
        _mm256_add_epi32(_mm256_add_epi32(down, down), _mm256_add_epi32(across, _mm256_slli_epi32(across, 2)));
    const __m256i third = _mm256_add_epi32(_mm256_add_epi32(corners, error_right), slopes);
    const __m256i guess3 = _mm256_sub_epi32(up, _mm256_srai_epi32(third, 3));
    const __m256i guesses[2] = {pair(guess0, guess1), pair(guess2, guess3)};

    __m256i sums[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        int32_t ahead;
        memcpy(&ahead, r->parts + ((ptrdiff_t)step + 1) * PARTS + i * 2U, sizeof ahead);
        __m256i turned = turn_lanes(s->parts[i]);
        const int32_t behind = _mm256_cvtsi256_si32(turned);
        memcpy(r->parts + ((ptrdiff_t)step - 1 - RAMP) * PARTS + i * 2U, &behind, sizeof behind);
        turned = _mm256_blend_epi32(turned, _mm256_castsi128_si256(_mm_cvtsi32_si128(ahead)), 1);
        const __m256i here = _mm256_add_epi16(s->parts_up_right[i], s->parts[i]);
        __m256i right = turned;
        __m256i before = s->parts_here[i];
        if (at_edge) {
            before = _mm256_blendv_epi8(before, here, is_first);
            right = _mm256_blendv_epi8(right, here, is_last);
        }
        sums[i] = _mm256_add_epi16(_mm256_add_epi16(here, before), right);
        s->parts_here[i] = here;
        s->parts_up_right[i] = turned;
    }

    __m256i guess = weigh_lanes(guesses, sums);
    const __m256i signs =
        _mm256_or_si256(_mm256_xor_si256(error_up, error_left), _mm256_xor_si256(error_up, error_corner));
    const __m256i alike = _mm256_cmpgt_epi32(signs, _mm256_setzero_si256());
    const __m256i least = _mm256_min_epi32(_mm256_min_epi32(left, up), up_right);
    const __m256i most = _mm256_max_epi32(_mm256_max_epi32(left, up), up_right);
    guess = _mm256_blendv_epi8(_mm256_max_epi32(_mm256_min_epi32(guess, most), least), guess, alike);
    __m256i error = _mm256_sub_epi32(guess, sample);

    const __m256i samples = pair(sample, sample);
    for (uint32_t i = 0; i < 2U; ++i) {
        const __m256i size = _mm256_abs_epi16(_mm256_sub_epi16(guesses[i], samples));
        s->parts[i] = _mm256_srli_epi16(_mm256_add_epi16(size, _mm256_set1_epi16(3)), 3);
    }
    if (at_edge) {
        const __m256i is_before = _mm256_srai_epi32(x, 31);
        error = _mm256_andnot_si256(is_before, error);
        s->parts[0] = _mm256_andnot_si256(is_before, s->parts[0]);
        s->parts[1] = _mm256_andnot_si256(is_before, s->parts[1]);
    }
    s->up_before = s->up;
    s->up = up;
    s->up_right = next_up_right;
    s->sample = sample;
    s->error_up = error_up;
    s->error_up_right = next_error_right;
    s->error = error;
    return error;
}

/* Rows of eight numbers become columns. */
TIT_AVX2 static inline void turn_block(__m128i v[BLOCK]) {
    const __m128i a0 = _mm_unpacklo_epi16(v[0], v[1]);
    const __m128i a1 = _mm_unpackhi_epi16(v[0], v[1]);
    const __m128i a2 = _mm_unpacklo_epi16(v[2], v[3]);
    const __m128i a3 = _mm_unpackhi_epi16(v[2], v[3]);
    const __m128i a4 = _mm_unpacklo_epi16(v[4], v[5]);
    const __m128i a5 = _mm_unpackhi_epi16(v[4], v[5]);
    const __m128i a6 = _mm_unpacklo_epi16(v[6], v[7]);
    const __m128i a7 = _mm_unpackhi_epi16(v[6], v[7]);
    const __m128i b0 = _mm_unpacklo_epi32(a0, a2);
    const __m128i b1 = _mm_unpackhi_epi32(a0, a2);
    const __m128i b2 = _mm_unpacklo_epi32(a1, a3);
    const __m128i b3 = _mm_unpackhi_epi32(a1, a3);
    const __m128i b4 = _mm_unpacklo_epi32(a4, a6);
    const __m128i b5 = _mm_unpackhi_epi32(a4, a6);
    const __m128i b6 = _mm_unpacklo_epi32(a5, a7);
    const __m128i b7 = _mm_unpackhi_epi32(a5, a7);
    v[0] = _mm_unpacklo_epi64(b0, b4);
    v[1] = _mm_unpackhi_epi64(b0, b4);
    v[2] = _mm_unpacklo_epi64(b1, b5);
    v[3] = _mm_unpackhi_epi64(b1, b5);
    v[4] = _mm_unpacklo_epi64(b2, b6);
    v[5] = _mm_unpackhi_epi64(b2, b6);
    v[6] = _mm_unpacklo_epi64(b3, b7);
    v[7] = _mm_unpackhi_epi64(b3, b7);
}

TIT_AVX2 static inline __m256i load(const void *from) {
    return _mm256_loadu_si256((const __m256i *)from);
}

/* Whether a whole block of samples and all that they are guessed from are 0, so that every error will be 0 as well. */
TIT_AVX2 static bool is_nothing(const lane_state *s, const lane_rows *r, int32_t start, const __m128i block[BLOCK]) {
    __m128i any = _mm_or_si128(block[0], block[1]);
    for (uint32_t i = 2; i < BLOCK; ++i) {
        any = _mm_or_si128(any, block[i]);
    }
    if (!_mm_testz_si128(any, any)) {
        return false;
    }
    __m256i all = _mm256_or_si256(load(r->parts + (ptrdiff_t)start * PARTS), load(r->parts + (start + 4) * PARTS));
    all = _mm256_or_si256(all, load(r->parts + (start + 8) * PARTS));
    all = _mm256_or_si256(all, _mm256_or_si256(load(r->up + start), load(r->above + start)));
    all = _mm256_or_si256(all, load(r->errors_up + start));
    static_assert(sizeof *s % sizeof all == 0, "the state is made of vectors");
    const unsigned char *state = (const unsigned char *)s;
    for (size_t i = 0; i < sizeof *s; i += sizeof all) {
        all = _mm256_or_si256(all, load(state + i));
    }
    return _mm256_testz_si256(all, all) != 0;
}

TIT_AVX2 void tit_lanes_weigh(tit_strip *strip, uint32_t channel, uint32_t width) {
    const size_t stride = strip->stride;
    const int16_t *samples[LANES];
    int16_t *errors[LANES];
    const int16_t *first = strip->samples[channel] + 2U * stride;
    for (uint32_t i = 0; i < LANES; ++i) {
        const uint32_t row = (i < strip->rows) ? i : strip->rows - 1U;
        samples[i] = first + row * stride;
        errors[i] = strip->errors[channel] + (1U + i) * stride;
    }
    const lane_rows r = {
        .up = first - stride,
        .above = first - 2U * stride,
        .errors_up = strip->errors[channel],
        .parts = strip->parts[channel],
        .width = (int32_t)width,
    };
    const __m256i zero = _mm256_setzero_si256();
    lane_state s = {
        .sample = zero,
        .up_right = _mm256_castsi128_si256(_mm_cvtsi32_si128(r.up[0] * 8)),
        .error_up_right = _mm256_castsi128_si256(_mm_cvtsi32_si128(r.errors_up[0])),
    };
    for (uint32_t i = 0; i < 2U; ++i) {
        uint32_t ahead;
        memcpy(&ahead, r.parts + i * 2U, sizeof ahead);
        s.parts_up_right[i] = _mm256_castsi128_si256(_mm_cvtsi32_si128((int32_t)ahead));
    }
    const int32_t steps = r.width + RAMP + 1; /* the parts are put down one step late */
    for (int32_t start = 0; start < steps; start += BLOCK) {
        __m128i block[BLOCK];
        for (int32_t i = 0; i < LANES; ++i) {
            block[i] =
                _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(const void *)(samples[i] + start - LAG * i)), 3);
        }
        turn_block(block);
        if (strip->is_sparse && start >= RAMP + 1 && is_nothing(&s, &r, start, block)) {
            memset(r.parts + ((ptrdiff_t)start - 1 - RAMP) * PARTS, 0, (size_t)BLOCK * PARTS * sizeof *r.parts);
            for (int32_t i = 0; i < LANES; ++i) {
                _mm_storeu_si128((__m128i *)(void *)(errors[i] + start - LAG * i), _mm_setzero_si128());
            }
            continue;
        }
        const bool at_edge = start <= RAMP || start + BLOCK >= r.width;
        for (int32_t i = 0; i < BLOCK; ++i) {
            const __m256i sample = _mm256_cvtepi16_epi32(block[i]);
            const __m256i error =
                at_edge ? step_lanes(&s, &r, start + i, sample, true) : step_lanes(&s, &r, start + i, sample, false);
            block[i] = _mm_packs_epi32(_mm256_castsi256_si128(error), _mm256_extracti128_si256(error, 1));
        }
        turn_block(block);
        for (int32_t i = 0; i < LANES; ++i) {
            _mm_storeu_si128((__m128i *)(void *)(errors[i] + start - LAG * i), block[i]);
        }
    }
}

TIT_AVX2 static inline __m256i levels(__m256i size, const int16_t *limits, uint32_t count) {
    __m256i level = _mm256_setzero_si256();
    for (uint32_t i = 0; i < count; ++i) {
        level = _mm256_sub_epi16(level, _mm256_cmpgt_epi16(size, _mm256_set1_epi16(limits[i])));
    }
    return level;
}

TIT_AVX2 static inline __m256i larger_size(__m256i a, __m256i b) {
    return _mm256_max_epi16(_mm256_abs_epi16(a), _mm256_abs_epi16(b));
}

TIT_AVX2 static inline __m256i pack_signs(__m256i v) {
    return _mm256_xor_si256(_mm256_add_epi16(v, v), _mm256_srai_epi16(v, 15));
}

TIT_AVX2 void tit_lanes_describe(tit_strip *strip, uint32_t channel, uint32_t row, uint32_t width) {
    const size_t stride = strip->stride;
    const int16_t *at = strip->samples[channel] + (2U + row) * stride;
    const int16_t *up = at - stride;
    const int16_t *errors = strip->errors[channel] + (1U + row) * stride;
    const int16_t *errors_up = errors - stride;
    uint32_t *numbers = strip->numbers + row * stride;
    uint16_t *gradients = strip->gradients + row * stride;
    uint16_t *cells = strip->cells + row * stride;
    const bool has_before = tit_has_before(channel);
    const bool has_up = strip->first + row > 0U;
    const bool is_light = strip->is_light[channel];
    for (uint32_t x = 1; x < width; x += 16U) {
        const __m256i value = load(at + x);
        const __m256i w = load(at + x - 1U);
        const __m256i n = has_up ? load(up + x) : w;
        const __m256i nw = has_up ? load(up + x - 1U) : w;
        const __m256i ne = has_up ? load(up + x + 1U) : w;
        const __m256i nn = has_up ? load(up + x - stride) : w;
        if (strip->is_sparse) {
            __m256i levels_of = _mm256_or_si256(_mm256_or_si256(value, w), _mm256_or_si256(n, nw));
            levels_of = is_light ? _mm256_or_si256(levels_of, _mm256_or_si256(ne, nn)) : levels_of;
            const __m256i misses =
                _mm256_or_si256(_mm256_or_si256(load(errors + x), load(errors + x - 1U)),
                                is_light ? _mm256_setzero_si256()
                                         : _mm256_or_si256(load(errors_up + x - 1U), load(errors_up + x + 1U)));
            const __m256i before = has_before ? load(gradients + x) : _mm256_setzero_si256();
            const __m256i any = _mm256_or_si256(_mm256_or_si256(levels_of, misses), before);
            if (_mm256_testz_si256(any, any)) {
                _mm256_storeu_si256((__m256i *)(void *)(cells + x), any);
                _mm256_storeu_si256((__m256i *)(void *)(gradients + x), any);
                _mm256_storeu_si256((__m256i *)(void *)(numbers + x), any);
                _mm256_storeu_si256((__m256i *)(void *)(numbers + x + 8U), any);
                continue;
            }
        }
        const __m256i across = _mm256_sub_epi16(w, nw);
        const __m256i down = _mm256_sub_epi16(nw, n);
        __m256i slope = larger_size(across, down);
        if (is_light) {
            slope = _mm256_max_epi16(slope, larger_size(_mm256_sub_epi16(n, ne), _mm256_sub_epi16(n, nn)));
            slope = levels(slope, tit_steep_limits, TIT_STEEP_LEVELS - 1U);
        } else {
            slope = levels(slope, tit_slope_limits, TIT_SLOPE_LEVELS - 1U);
        }
        const __m256i last = load(errors + x - 1U);
        const __m256i error = is_light ? _mm256_abs_epi16(last)
                                       : _mm256_max_epi16(larger_size(last, load(errors_up + x - 1U)),
                                                          larger_size(load(errors_up + x), load(errors_up + x + 1U)));
        __m256i cell = is_light ? levels(error, tit_miss_limits, TIT_MISS_LEVELS - 1U)
                                : levels(error, tit_error_limits, TIT_ERROR_LEVELS - 1U);
        cell = _mm256_mullo_epi16(cell, _mm256_set1_epi16(TIT_BEFORE_LEVELS));
        if (has_before) {
            const __m256i before = _mm256_srli_epi16(_mm256_add_epi16(load(gradients + x), _mm256_set1_epi16(1)), 1);
            cell = _mm256_add_epi16(cell, levels(before, tit_before_limits, TIT_BEFORE_LEVELS - 1U));
        }
        const __m256i slopes = _mm256_set1_epi16((int16_t)tit_slope_levels(is_light));
        cell = _mm256_add_epi16(_mm256_mullo_epi16(cell, slopes), slope);
        _mm256_storeu_si256((__m256i *)(void *)(cells + x), cell);

        const __m256i low = _mm256_min_epi16(w, n);
        const __m256i high = _mm256_max_epi16(w, n);
        const __m256i guess = _mm256_max_epi16(_mm256_min_epi16(_mm256_sub_epi16(w, down), high), low);
        const __m256i gradient = pack_signs(_mm256_sub_epi16(value, guess));
        _mm256_storeu_si256((__m256i *)(void *)(gradients + x), gradient);
        const __m256i rounded = _mm256_srai_epi16(_mm256_add_epi16(load(errors + x), _mm256_set1_epi16(3)), 3);
        const __m256i both = _mm256_add_epi16(w, n);
        const __m256i mean = _mm256_srai_epi16(_mm256_sub_epi16(both, _mm256_srai_epi16(both, 15)), 1);
        const __m256i weighted = is_light ? pack_signs(_mm256_sub_epi16(value, mean))
                                          : pack_signs(_mm256_sub_epi16(_mm256_setzero_si256(), rounded));
        const __m256i even = _mm256_unpacklo_epi16(weighted, gradient);
        const __m256i odd = _mm256_unpackhi_epi16(weighted, gradient);
        _mm256_storeu_si256((__m256i *)(void *)(numbers + x), _mm256_permute2x128_si256(even, odd, 0x20));
        _mm256_storeu_si256((__m256i *)(void *)(numbers + x + 8U), _mm256_permute2x128_si256(even, odd, 0x31));
    }
}

/* Joins two halves of numbers that fit 16 bits. */
TIT_AVX2 static inline __m256i narrow(__m256i low, __m256i high) {
    return _mm256_permute4x64_epi64(_mm256_packs_epi32(low, high), 0xD8);
}

TIT_AVX2 static inline __m256i channel_of_cells(__m256i low, __m256i high, int channel) {
    const __m128i shift = _mm_cvtsi32_si128(23 - 9 * channel);
    return narrow(_mm256_srai_epi32(_mm256_sll_epi32(low, shift), 23),
                  _mm256_srai_epi32(_mm256_sll_epi32(high, shift), 23));
}

TIT_AVX2 static inline __attribute__((always_inline)) void put_channels(tit_transform transform, bool has_alpha,
                                                                        uint32_t x, __m256i v[TIT_PHOTO_CHANNELS],
                                                                        int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    if (transform == TIT_TRANSFORM_GREEN) {
        const __m256i red = _mm256_sub_epi16(v[0], v[1]);
        v[2] = _mm256_sub_epi16(v[2], v[1]);
        v[0] = v[1];
        v[1] = red;
    } else {
        v[1] = _mm256_sub_epi16(v[1], v[0]);
        const __m256i middle = _mm256_add_epi16(v[0], _mm256_srai_epi16(v[1], 1));
        v[2] = _mm256_sub_epi16(v[2], middle);
        v[0] = _mm256_add_epi16(middle, _mm256_srai_epi16(v[2], 1));
    }
    _mm256_storeu_si256((__m256i *)(void *)(rows[0] + x), v[0]);
    _mm256_storeu_si256((__m256i *)(void *)(rows[1] + x), v[1]);
    _mm256_storeu_si256((__m256i *)(void *)(rows[2] + x), v[2]);
    if (has_alpha) {
        _mm256_storeu_si256((__m256i *)(void *)(rows[3] + x), v[3]);
    }
}

TIT_AVX2 static inline __m256i load_halves(const uint8_t *from, size_t step) {
    const __m256i low = _mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)from));
    return _mm256_inserti128_si256(low, _mm_loadu_si128((const __m128i *)(const void *)(from + step)), 1);
}

/* Reads 16 pixels of 3 or 4 bytes, and with those of 3 also the 4 bytes behind them. order sorts four pixels. */
TIT_AVX2 static inline void split_pixels(const uint8_t *from, size_t four, __m256i order,
                                         __m256i v[TIT_PHOTO_CHANNELS]) {
    const __m256i pairs = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    const __m256i low = _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(load_halves(from, four), order), pairs);
    const __m256i high =
        _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(load_halves(from + 2U * four, four), order), pairs);
    const __m256i even = _mm256_unpacklo_epi64(low, high);
    const __m256i odd = _mm256_unpackhi_epi64(low, high);
    v[0] = _mm256_cvtepu8_epi16(_mm256_castsi256_si128(even));
    v[1] = _mm256_cvtepu8_epi16(_mm256_castsi256_si128(odd));
    v[2] = _mm256_cvtepu8_epi16(_mm256_extracti128_si256(even, 1));
    v[3] = _mm256_cvtepu8_epi16(_mm256_extracti128_si256(odd, 1));
}

TIT_AVX2 static inline __attribute__((always_inline)) void load_pixels(const tit_photo_group *g, uint32_t y,
                                                                       tit_transform transform, bool has_alpha,
                                                                       int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    enum { SPARE = 2 }; /* pixels of three bytes that make up the four that are read behind a vector */
    const tit_view *view = g->pixels->view;
    const __m128i fours = _mm_setr_epi8(0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15);
    const __m128i threes = _mm_setr_epi8(0, 3, 6, 9, 1, 4, 7, 10, 2, 5, 8, 11, -1, -1, -1, -1);
    const __m128i order = (view->bytes == 3U) ? threes : fours;
    const __m256i sorted = _mm256_broadcastsi128_si256(view->is_swapped ? _mm_shuffle_epi32(order, 0xC6) : order);
    const uint8_t *from = view->pixels + (g->y + y) * view->stride + (size_t)g->x * view->bytes;
    const uint32_t left = view->width - g->x;
    __m256i v[TIT_PHOTO_CHANNELS];
    uint32_t x = 0;
    for (; x < g->width && x + AT_ONCE + SPARE <= left; x += AT_ONCE) {
        split_pixels(from + (size_t)x * view->bytes, (size_t)4U * view->bytes, sorted, v);
        put_channels(transform, has_alpha, x, v, rows);
    }
    for (; x < g->width; x += AT_ONCE) { /* near the end of the picture's row */
        uint32_t last[AT_ONCE] = {0};
        tit_load_pixels(view, g->x + x, g->y + y, (g->width - x < AT_ONCE) ? g->width - x : AT_ONCE, last);
        split_pixels((const uint8_t *)last, sizeof last / 4U, _mm256_broadcastsi128_si256(fours), v);
        put_channels(transform, has_alpha, x, v, rows);
    }
}

TIT_AVX2 static inline __attribute__((always_inline)) void load_cells(const tit_photo_group *g, uint32_t y,
                                                                      tit_transform transform, bool has_alpha,
                                                                      int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    const uint32_t *in = g->pixels->cells[g->y + y] + g->x;
    for (uint32_t x = 0; x < g->width; x += AT_ONCE) {
        uint32_t last[AT_ONCE] = {0};
        const uint32_t *from = in + x;
        if (g->width - x < AT_ONCE) {
            memcpy(last, from, (size_t)(g->width - x) * sizeof *last);
            from = last;
        }
        const __m256i low = load(from);
        const __m256i high = load(from + AT_ONCE / 2);
        __m256i v[TIT_PHOTO_CHANNELS] = {0};
        for (int c = 0; c < TIT_PHOTO_CHANNELS - 1; ++c) {
            v[c] = channel_of_cells(low, high, c);
        }
        put_channels(transform, has_alpha, x, v, rows);
    }
}

/* Transform and channels are known here, so that nothing is asked for each pixel. */
TIT_AVX2 static inline __attribute__((always_inline)) void load_transformed(const tit_photo_group *g, uint32_t y,
                                                                            tit_transform transform,
                                                                            int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    if (g->pixels->cells != NULL) {
        load_cells(g, y, transform, g->channels == TIT_PHOTO_CHANNELS, rows);
    } else if (g->channels == TIT_PHOTO_CHANNELS) {
        load_pixels(g, y, transform, true, rows);
    } else {
        load_pixels(g, y, transform, false, rows);
    }
}

TIT_AVX2 void tit_lanes_load(const tit_photo_group *g, uint32_t y, int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    if (g->transform == TIT_TRANSFORM_GREEN) {
        load_transformed(g, y, TIT_TRANSFORM_GREEN, rows);
    } else {
        load_transformed(g, y, TIT_TRANSFORM_LUMA, rows);
    }
}

/* The exponent of a float and the two bits below it are a logarithm in quarters. */
TIT_AVX2 static inline __m256i quarters(__m256i v) {
    const __m256i image = _mm256_castps_si256(_mm256_cvtepi32_ps(v));
    return _mm256_sub_epi32(_mm256_srli_epi32(image, 21), _mm256_set1_epi32(127 * 4));
}

TIT_AVX2 uint32_t tit_lanes_rough_bits(const int16_t *row, const int16_t *up, uint32_t *x, uint32_t width) {
    __m256i sum = _mm256_setzero_si256();
    uint32_t at = *x;
    for (; at + 16U <= width; at += 16U) {
        const __m256i w = load(row + at - 1U);
        const __m256i n = load(up + at);
        const __m256i sloped = _mm256_sub_epi16(_mm256_add_epi16(w, n), load(up + at - 1U));
        const __m256i guess =
            _mm256_max_epi16(_mm256_min_epi16(sloped, _mm256_max_epi16(w, n)), _mm256_min_epi16(w, n));
        const __m256i size = _mm256_abs_epi16(_mm256_sub_epi16(load(row + at), guess));
        const __m256i odd = _mm256_add_epi16(_mm256_add_epi16(size, size), _mm256_set1_epi16(1));
        sum = _mm256_add_epi32(sum, quarters(_mm256_and_si256(odd, _mm256_set1_epi32(0xFFFF))));
        sum = _mm256_add_epi32(sum, quarters(_mm256_srli_epi32(odd, 16)));
    }
    *x = at;
    uint32_t lanes[8];
    _mm256_storeu_si256((__m256i *)(void *)lanes, sum);
    uint32_t total = 0;
    for (uint32_t i = 0; i < 8U; ++i) {
        total += lanes[i];
    }
    return total;
}

#else

void tit_lanes_load(const tit_photo_group *group, uint32_t y, int16_t *const rows[TIT_PHOTO_CHANNELS]) {
    (void)group;
    (void)y;
    (void)rows;
}

uint32_t tit_lanes_rough_bits(const int16_t *row, const int16_t *up, uint32_t *x, uint32_t width) {
    (void)row;
    (void)up;
    (void)x;
    (void)width;
    return 0U;
}

void tit_lanes_weigh(tit_strip *strip, uint32_t channel, uint32_t width) {
    (void)strip;
    (void)channel;
    (void)width;
}

void tit_lanes_describe(tit_strip *strip, uint32_t channel, uint32_t row, uint32_t width) {
    (void)strip;
    (void)channel;
    (void)row;
    (void)width;
}

#endif
