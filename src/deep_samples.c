#include "deep.h"

#include <string.h>

#include "cpu.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

#define ALWAYS_INLINE inline __attribute__((always_inline))

enum {
    LANES = 8,
    RGB_BYTES = 6, /* of a pixel with samples of 16 bits, */
    RGBA_BYTES = 8, /* and with alpha */
    ROUND_SHIFT = 24, /* 255 times this, and a half, just fits 32 bits */
};

static ALWAYS_INLINE int32_t sample_at(const tit_deep *d, const uint8_t *pixel, uint32_t channel) {
    if (channel == TIT_DEEP_CHANNELS - 1U && !d->has_alpha) {
        return d->most;
    }
    const uint32_t place = (d->is_grey && channel < TIT_DEEP_CHANNELS - 1U) ? 0U : d->places[channel];
    uint16_t sample = pixel[place];
    if (d->is_wide) {
        memcpy(&sample, pixel + 2U * place, sizeof sample);
    }
    return sample;
}

#if TIT_VECTORS
/* The samples of eight pixels, those of each channel in their order. */
typedef struct eight_pixels {
    __m256i samples[TIT_DEEP_CHANNELS];
} eight_pixels;

/* Puts the samples of a channel of two pixels side by side. Those of alpha become 0 where there is none. */
TIT_AVX2 static ALWAYS_INLINE __m128i pair_shuffle(const tit_deep *d) {
    uint8_t from[16];
    for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
        const uint32_t at = 2U * d->places[c];
        const bool is_there = c < TIT_DEEP_CHANNELS - 1U || d->has_alpha;
        for (uint32_t i = 0; i < 4U; ++i) {
            from[4U * c + i] = (uint8_t)(is_there ? at + i % 2U + i / 2U * d->pixel_bytes : 0x80U);
        }
    }
    return _mm_loadu_si128((const __m128i *)(const void *)from);
}

TIT_AVX2 static ALWAYS_INLINE __m256i load_pairs(const uint8_t *low, const uint8_t *high, __m128i shuffle) {
    const __m128i first = _mm_loadu_si128((const __m128i *)(const void *)low);
    const __m128i second = _mm_loadu_si128((const __m128i *)(const void *)high);
    return _mm256_shuffle_epi8(_mm256_set_m128i(second, first), _mm256_broadcastsi128_si256(shuffle));
}

/* Reads eight pixels of a layout, which is known where this is used, and in that of three samples 4 bytes more. */
TIT_AVX2 static ALWAYS_INLINE eight_pixels load_eight(const uint8_t *from, uint32_t pixel_bytes, bool is_wide,
                                                      bool is_grey, int32_t most, __m128i shuffle) {
    eight_pixels p;
    const __m256i opaque = _mm256_set1_epi32(most);
    if (is_grey) {
        const __m128i half = _mm_loadu_si128((const __m128i *)(const void *)from);
        __m256i grey;
        __m256i alpha = opaque;
        if (pixel_bytes == 1U) {
            grey = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(const void *)from));
        } else if (pixel_bytes == 2U && is_wide) {
            grey = _mm256_cvtepu16_epi32(half);
        } else if (pixel_bytes == 2U) {
            grey = _mm256_cvtepu16_epi32(_mm_and_si128(half, _mm_set1_epi16(UINT8_MAX)));
            alpha = _mm256_cvtepu16_epi32(_mm_srli_epi16(half, 8));
        } else {
            const __m256i both = _mm256_loadu_si256((const __m256i *)(const void *)from);
            grey = _mm256_and_si256(both, _mm256_set1_epi32(UINT16_MAX));
            alpha = _mm256_srli_epi32(both, 16);
        }
        p = (eight_pixels){{grey, grey, grey, alpha}};
        return p;
    }
    const size_t two = (size_t)2U * pixel_bytes;
    const __m256i even = load_pairs(from, from + 2U * two, shuffle);
    const __m256i odd = load_pairs(from + two, from + 3U * two, shuffle);
    const __m256i first = _mm256_permute4x64_epi64(_mm256_unpacklo_epi32(even, odd), 0xD8);
    const __m256i last = _mm256_permute4x64_epi64(_mm256_unpackhi_epi32(even, odd), 0xD8);
    p.samples[0] = _mm256_cvtepu16_epi32(_mm256_castsi256_si128(first));
    p.samples[1] = _mm256_cvtepu16_epi32(_mm256_extracti128_si256(first, 1));
    p.samples[2] = _mm256_cvtepu16_epi32(_mm256_castsi256_si128(last));
    p.samples[3] = (pixel_bytes == RGBA_BYTES) ? _mm256_cvtepu16_epi32(_mm256_extracti128_si256(last, 1)) : opaque;
    return p;
}

/* How many of the next pixels can be read in whole vectors. */
static uint32_t whole_vectors(const tit_deep *d, uint32_t count) {
    const uint32_t more = (d->pixel_bytes == RGB_BYTES) ? 1U : 0U; /* pixels whose bytes are read too */
    return (count >= more) ? (count - more) / LANES * LANES : 0U;
}

TIT_AVX2 static ALWAYS_INLINE void load_layout(const tit_deep *d, const uint8_t *from, uint32_t count,
                                               uint32_t pixel_bytes, bool is_wide, bool is_grey,
                                               int32_t *const rows[TIT_DEEP_CHANNELS]) {
    const __m128i shuffle = is_grey ? _mm_setzero_si128() : pair_shuffle(d);
    for (uint32_t x = 0; x < count; x += LANES) {
        const eight_pixels p =
            load_eight(from + (size_t)x * pixel_bytes, pixel_bytes, is_wide, is_grey, d->most, shuffle);
        for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
            if (rows[c] != NULL) {
                _mm256_storeu_si256((__m256i *)(void *)(rows[c] + x), p.samples[c]);
            }
        }
    }
}

TIT_AVX2 static ALWAYS_INLINE void round_layout(const tit_deep *d, const uint8_t *from, uint32_t count,
                                                uint32_t pixel_bytes, bool is_wide, bool is_grey, uint32_t *to,
                                                tit_sample_notes *notes) {
    const __m128i shuffle = is_grey ? _mm_setzero_si128() : pair_shuffle(d);
    const __m256i factor = _mm256_set1_epi32((int32_t)notes->factor);
    const __m256i half = _mm256_set1_epi32(1 << (ROUND_SHIFT - 1));
    const __m256i scale = _mm256_set1_epi32(notes->scale);
    __m256i largest = _mm256_setzero_si256();
    __m256i least_alpha = _mm256_set1_epi32(d->most);
    __m256i uneven = _mm256_setzero_si256();
    for (uint32_t x = 0; x < count; x += LANES) {
        const eight_pixels p =
            load_eight(from + (size_t)x * pixel_bytes, pixel_bytes, is_wide, is_grey, d->most, shuffle);
        __m256i rounded = _mm256_setzero_si256();
        __m256i byte = rounded;
        for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
            if (!is_grey || c == 0U || c == TIT_DEEP_CHANNELS - 1U) { /* the others are as the one before */
                const __m256i product = _mm256_mullo_epi32(p.samples[c], factor);
                byte = _mm256_srli_epi32(_mm256_add_epi32(product, half), ROUND_SHIFT);
                largest = _mm256_max_epi32(largest, p.samples[c]);
                const __m256i back = _mm256_mullo_epi32(byte, scale);
                uneven = _mm256_or_si256(uneven, _mm256_xor_si256(back, p.samples[c]));
            }
            rounded = _mm256_or_si256(rounded, _mm256_slli_epi32(byte, (int)(8U * c)));
        }
        least_alpha = _mm256_min_epi32(least_alpha, p.samples[TIT_DEEP_CHANNELS - 1]);
        _mm256_storeu_si256((__m256i *)(void *)(to + x), rounded);
    }
    int32_t lanes[3][LANES];
    _mm256_storeu_si256((__m256i *)(void *)lanes[0], largest);
    _mm256_storeu_si256((__m256i *)(void *)lanes[1], least_alpha);
    _mm256_storeu_si256((__m256i *)(void *)lanes[2], uneven);
    for (uint32_t i = 0; i < LANES; ++i) {
        notes->largest = (lanes[0][i] > notes->largest) ? lanes[0][i] : notes->largest;
        notes->least_alpha = (lanes[1][i] < notes->least_alpha) ? lanes[1][i] : notes->least_alpha;
        notes->uneven |= lanes[2][i];
    }
}

TIT_AVX2 static void load_fast(const tit_deep *d, const uint8_t *from, uint32_t count,
                               int32_t *const rows[TIT_DEEP_CHANNELS]) {
    if (d->pixel_bytes == RGB_BYTES) {
        load_layout(d, from, count, RGB_BYTES, true, false, rows);
    } else if (d->pixel_bytes == RGBA_BYTES) {
        load_layout(d, from, count, RGBA_BYTES, true, false, rows);
    } else if (d->pixel_bytes == 1U) {
        load_layout(d, from, count, 1U, false, true, rows);
    } else if (d->pixel_bytes == 2U) {
        load_layout(d, from, count, 2U, d->is_wide, true, rows);
    } else {
        load_layout(d, from, count, 4U, true, true, rows);
    }
}

TIT_AVX2 static void round_fast(const tit_deep *d, const uint8_t *from, uint32_t count, uint32_t *to,
                                tit_sample_notes *notes) {
    if (d->pixel_bytes == RGB_BYTES) {
        round_layout(d, from, count, RGB_BYTES, true, false, to, notes);
    } else if (d->pixel_bytes == RGBA_BYTES) {
        round_layout(d, from, count, RGBA_BYTES, true, false, to, notes);
    } else if (d->pixel_bytes == 1U) {
        round_layout(d, from, count, 1U, false, true, to, notes);
    } else if (d->pixel_bytes == 2U) {
        round_layout(d, from, count, 2U, d->is_wide, true, to, notes);
    } else {
        round_layout(d, from, count, 4U, true, true, to, notes);
    }
}
#endif

void tit_deep_load(const tit_deep *d, uint32_t x, uint32_t y, uint32_t count, int32_t *const rows[TIT_DEEP_CHANNELS]) {
    const uint8_t *from = d->pixels + y * d->stride + (size_t)x * d->pixel_bytes;
    uint32_t done = 0;
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        done = whole_vectors(d, count);
        load_fast(d, from, done, rows);
    }
#endif
    for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
        for (uint32_t i = done; rows[c] != NULL && i < count; ++i) {
            rows[c][i] = sample_at(d, from + (size_t)i * d->pixel_bytes, c);
        }
    }
}

tit_sample_notes tit_deep_start_notes(const tit_deep *d) {
    return (tit_sample_notes){
        .factor = (uint32_t)(((UINT64_C(255) << ROUND_SHIFT) + (uint32_t)d->most / 2U) / (uint32_t)d->most),
        .scale = (d->most % 255 == 0) ? d->most / 255 : 0,
        .least_alpha = d->most,
    };
}

void tit_deep_round(const tit_deep *d, uint32_t y, uint32_t *to, tit_sample_notes *notes) {
    const uint8_t *from = d->pixels + y * d->stride;
    uint32_t x = 0;
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        x = whole_vectors(d, d->width);
        round_fast(d, from, x, to, notes);
    }
#endif
    for (; x < d->width; ++x) {
        to[x] = 0;
        for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
            const int32_t sample = sample_at(d, from + (size_t)x * d->pixel_bytes, c);
            const uint32_t byte = ((uint32_t)sample * notes->factor + (1U << (ROUND_SHIFT - 1))) >> ROUND_SHIFT;
            notes->largest = (sample > notes->largest) ? sample : notes->largest;
            notes->least_alpha =
                (c == TIT_DEEP_CHANNELS - 1U && sample < notes->least_alpha) ? sample : notes->least_alpha;
            notes->uneven |= (int32_t)byte * notes->scale ^ sample;
            to[x] |= byte << (8U * c);
        }
    }
}
