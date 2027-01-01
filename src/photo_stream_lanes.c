#include "photo_stream_lanes.h"

#include "cpu.h"

#if TIT_X86

#include <immintrin.h>

/*
 * How a number changes a state, in one word: the reciprocal of its symbol's frequency, rounded down, and above it where
 * the places of the symbol start, the frequency and how many raw bits follow.
 */
enum {
    LANES = TIT_STREAM_LANES,
    MOST = TIT_MOST_STREAM_LANES,
    SETS = MOST / LANES, /* vectors of states */
    FREQ_AT = TIT_ANS_LOG_SCALE,
    RAW_AT = FREQ_AT + TIT_ANS_LOG_SCALE + 1,
    COUNT_AT = 26, /* in what a number puts: the bits, and above them how many these are, 26 at most */
    GIVEN = 16, /* bits that a state gives up at once */
    MOST_HELD = 56, /* bits that may join those which are left of a byte */
};

void tit_lanes_prepare(tit_lane_codes *lanes, const tit_stream_codes *codes, uint32_t count) {
    lanes->places = codes->places;
    for (uint32_t i = 0; i < count << TIT_PHOTO_NUMBER_BITS; ++i) {
        const tit_stream_symbol *s = &codes->symbols[codes->symbol_of[i]];
        const uint32_t first = s->first % TIT_ANS_SCALE;
        const uint32_t reciprocal = (s->freq > 1U) ? (uint32_t)((UINT64_C(1) << 32U) / s->freq) : UINT32_MAX;
        lanes->symbols[i] = (uint64_t)(first | s->freq << FREQ_AT | s->raw_bits << RAW_AT) << 32U | reciprocal;
    }
}

/* Turns rows of eight into columns. */
TIT_AVX2 static inline void turn_numbers(const tit_packed *const from[LANES], size_t at, __m128i out[LANES]) {
    __m128i a[LANES];
    __m128i b[LANES];
    for (uint32_t i = 0; i < LANES; ++i) {
        a[i] = _mm_loadu_si128((const __m128i *)(const void *)(from[i] + at));
    }
    for (uint32_t i = 0; i < LANES / 2; ++i) {
        b[2U * i] = _mm_unpacklo_epi16(a[i], a[i + 4U]);
        b[2U * i + 1U] = _mm_unpackhi_epi16(a[i], a[i + 4U]);
    }
    for (uint32_t i = 0; i < LANES / 2; ++i) {
        a[2U * i] = _mm_unpacklo_epi16(b[i], b[i + 4U]);
        a[2U * i + 1U] = _mm_unpackhi_epi16(b[i], b[i + 4U]);
    }
    for (uint32_t i = 0; i < LANES / 2; ++i) {
        out[2U * i] = _mm_unpacklo_epi16(a[i], a[i + 4U]);
        out[2U * i + 1U] = _mm_unpackhi_epi16(a[i], a[i + 4U]);
    }
}

TIT_AVX2 static inline void turn_words(__m256i v[LANES]) {
    __m256i a[LANES];
    __m256i b[LANES];
    for (uint32_t i = 0; i < LANES; i += 2U) {
        a[i] = _mm256_unpacklo_epi32(v[i], v[i + 1U]);
        a[i + 1U] = _mm256_unpackhi_epi32(v[i], v[i + 1U]);
    }
    for (uint32_t i = 0; i < LANES; i += 4U) {
        b[i] = _mm256_unpacklo_epi64(a[i], a[i + 2U]);
        b[i + 1U] = _mm256_unpackhi_epi64(a[i], a[i + 2U]);
        b[i + 2U] = _mm256_unpacklo_epi64(a[i + 1U], a[i + 3U]);
        b[i + 3U] = _mm256_unpackhi_epi64(a[i + 1U], a[i + 3U]);
    }
    for (uint32_t i = 0; i < LANES / 2; ++i) {
        v[i] = _mm256_permute2x128_si256(b[i], b[i + 4U], 0x20);
        v[i + 4U] = _mm256_permute2x128_si256(b[i], b[i + 4U], 0x31);
    }
}

/* Reads what the numbers of all lanes do, reciprocals and the rest apart. */
TIT_AVX2 static inline void find_symbols(const tit_lane_codes *codes, __m128i packed, __m256i *reciprocal,
                                         __m256i *rest) {
    const __m256i index = _mm256_cvtepu16_epi32(packed);
    const long long *symbols = (const long long *)(const void *)codes->symbols;
    const __m256i low = _mm256_i32gather_epi64(symbols, _mm256_castsi256_si128(index), 8);
    const __m256i high = _mm256_i32gather_epi64(symbols, _mm256_extracti128_si256(index, 1), 8);
    const __m256 a = _mm256_castsi256_ps(low);
    const __m256 b = _mm256_castsi256_ps(high);
    *reciprocal = _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(a, b, 0x88)), 0xD8);
    *rest = _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(a, b, 0xDD)), 0xD8);
}

/*
 * Takes a number into each state and returns the bits that this puts. The quotient by a reciprocal that is rounded down
 * may be one too small, which the rest then shows.
 */
TIT_AVX2 static inline __m256i put_one(const tit_lane_codes *codes, __m128i packed, __m256i *states) {
    __m256i reciprocal;
    __m256i symbol;
    find_symbols(codes, packed, &reciprocal, &symbol);
    const __m256i ones = _mm256_set1_epi32(-1);
    const __m256i number = _mm256_cvtepu16_epi32(packed);
    const __m256i freq = _mm256_and_si256(_mm256_srli_epi32(symbol, FREQ_AT), _mm256_set1_epi32(2 * TIT_ANS_SCALE - 1));
    const __m256i raw = _mm256_srli_epi32(symbol, RAW_AT);
    const __m256i code = _mm256_slli_epi32(_mm256_srli_epi32(number, TIT_PHOTO_NUMBER_BITS), TIT_ANS_LOG_SCALE);
    const __m256i first = _mm256_or_si256(code, _mm256_and_si256(symbol, _mm256_set1_epi32(TIT_ANS_SCALE - 1)));
    const __m256i extra = _mm256_andnot_si256(_mm256_sllv_epi32(ones, raw), number);

    const __m256i before = *states;
    const __m256i top = _mm256_srli_epi32(before, 32 - TIT_ANS_LOG_SCALE);
    const __m256i keeps = _mm256_cmpgt_epi32(freq, top);
    const __m256i given = _mm256_andnot_si256(keeps, _mm256_set1_epi32(GIVEN));
    const __m256i state = _mm256_srlv_epi32(before, given);
    const __m256i even = _mm256_srli_epi64(_mm256_mul_epu32(state, reciprocal), 32);
    const __m256i odd = _mm256_mul_epu32(_mm256_srli_epi64(state, 32), _mm256_srli_epi64(reciprocal, 32));
    const __m256i turns = _mm256_blend_epi32(even, odd, 0xAA);
    const __m256i left =
        _mm256_and_si256(_mm256_sub_epi32(state, _mm256_mullo_epi16(turns, freq)), _mm256_set1_epi32(UINT16_MAX));
    const __m256i less = _mm256_sub_epi32(left, freq);
    const __m256i rest = _mm256_min_epu32(left, less);
    const __m256i too_few = _mm256_cmpgt_epi32(freq, left);
    const __m256i all_turns = _mm256_add_epi32(_mm256_sub_epi32(turns, ones), too_few);
    const __m256i place =
        _mm256_i32gather_epi32((const int *)(const void *)codes->places, _mm256_add_epi32(first, rest), 2);
    *states = _mm256_or_si256(_mm256_slli_epi32(all_turns, TIT_ANS_LOG_SCALE),
                              _mm256_and_si256(place, _mm256_set1_epi32(TIT_ANS_SCALE - 1)));

    const __m256i kept = _mm256_andnot_si256(_mm256_sllv_epi32(ones, given), before);
    const __m256i bits = _mm256_or_si256(_mm256_sllv_epi32(extra, given), kept);
    return _mm256_or_si256(bits, _mm256_slli_epi32(_mm256_add_epi32(raw, given), COUNT_AT));
}

TIT_AVX2 static inline __attribute__((always_inline)) void put_bits(tit_backward *b, uint64_t bits, uint64_t count) {
    b->bits = b->bits << count | bits;
    const uint64_t held = b->count + count;
    const uint64_t word = b->bits << (63U - held) << 1U;
    memcpy(b->at - sizeof word, &word, sizeof word);
    b->at -= held >> 3U;
    b->count = (uint32_t)(held & 7U);
}

/* Appends what eight numbers of a stream put, that of the last one first. Mostly four of them fit a word. */
TIT_AVX2 static inline void join(tit_backward *b, __m256i words) {
    const __m256i low_half = _mm256_set1_epi64x(UINT32_MAX);
    const __m256i counts = _mm256_srli_epi32(words, COUNT_AT);
    const __m256i values = _mm256_and_si256(words, _mm256_set1_epi32((1 << COUNT_AT) - 1));
    const __m256i low_counts = _mm256_and_si256(counts, low_half);
    const __m256i pairs = _mm256_or_si256(_mm256_and_si256(values, low_half),
                                          _mm256_sllv_epi64(_mm256_srli_epi64(values, 32), low_counts));
    const __m256i pair_counts = _mm256_add_epi64(low_counts, _mm256_srli_epi64(counts, 32));
    const __m256i fours = _mm256_or_si256(pairs, _mm256_sllv_epi64(_mm256_unpackhi_epi64(pairs, pairs), pair_counts));
    const __m256i four_counts = _mm256_add_epi64(pair_counts, _mm256_unpackhi_epi64(pair_counts, pair_counts));
    const uint64_t high_count = (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(four_counts, 1));
    const uint64_t low_count = (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(four_counts));
    if (high_count <= MOST_HELD && low_count <= MOST_HELD) {
        put_bits(b, (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(fours, 1)), high_count);
        put_bits(b, (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(fours)), low_count);
        return;
    }
    uint64_t pair[LANES / 2];
    uint64_t pair_count[LANES / 2];
    _mm256_storeu_si256((__m256i *)(void *)pair, pairs);
    _mm256_storeu_si256((__m256i *)(void *)pair_count, pair_counts);
    for (uint32_t k = LANES / 2; k-- > 0U;) {
        put_bits(b, pair[k], pair_count[k]);
    }
}

TIT_AVX2 static inline __attribute__((always_inline)) void
put_sets(const tit_lane_codes *lanes, const tit_stream_codes *codes, const tit_packed *const numbers[MOST],
         uint32_t sets, size_t count, tit_backward ends[MOST]) {
    const size_t whole = count - count % LANES;
    uint32_t each[MOST];
    for (uint32_t i = 0; i < sets * LANES; ++i) {
        tit_backward_put(&ends[i], codes, numbers[i] + whole, count - whole);
        each[i] = ends[i].state;
    }
    __m256i states[SETS];
    for (uint32_t s = 0; s < sets; ++s) {
        states[s] = _mm256_loadu_si256((const __m256i *)(const void *)(each + (size_t)s * LANES));
    }
    for (size_t at = whole; at > 0U;) {
        at -= LANES;
        __m128i packed[SETS][LANES];
        __m256i words[SETS][LANES];
        for (uint32_t s = 0; s < sets; ++s) {
            turn_numbers(numbers + (size_t)s * LANES, at, packed[s]);
        }
        for (uint32_t k = LANES; k-- > 0U;) {
            for (uint32_t s = 0; s < sets; ++s) {
                words[s][k] = put_one(lanes, packed[s][k], &states[s]);
            }
        }
        for (uint32_t s = 0; s < sets; ++s) {
            turn_words(words[s]);
            for (uint32_t i = 0; i < LANES; ++i) {
                join(&ends[s * LANES + i], words[s][i]);
            }
        }
    }
    for (uint32_t s = 0; s < sets; ++s) {
        _mm256_storeu_si256((__m256i *)(void *)(each + (size_t)s * LANES), states[s]);
    }
    for (uint32_t i = 0; i < sets * LANES; ++i) {
        ends[i].state = each[i];
    }
}

TIT_AVX2 static void put_few(const tit_lane_codes *lanes, const tit_stream_codes *codes,
                             const tit_packed *const numbers[MOST], size_t count, tit_backward ends[MOST]) {
    put_sets(lanes, codes, numbers, 1U, count, ends);
}

TIT_AVX2 static void put_all(const tit_lane_codes *lanes, const tit_stream_codes *codes,
                             const tit_packed *const numbers[MOST], size_t count, tit_backward ends[MOST]) {
    put_sets(lanes, codes, numbers, SETS, count, ends);
}

void tit_lanes_put(const tit_lane_codes *lanes, const tit_stream_codes *codes,
                   const tit_packed *const numbers[TIT_MOST_STREAM_LANES], bool all, size_t count,
                   tit_backward ends[TIT_MOST_STREAM_LANES]) {
    (all ? put_all : put_few)(lanes, codes, numbers, count, ends);
}

#endif
