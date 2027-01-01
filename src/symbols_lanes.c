#include "symbols_lanes.h"

#include "cpu.h"
#include "memory.h"

#if TIT_X86

#include <immintrin.h>

enum {
    LANES = TIT_SYMBOL_LANES,
    FREQ_AT = TIT_ANS_LOG_SCALE, /* in the rest of a symbol, above where its places start */
    AHEAD = 10 * 64, /* bytes of symbols that are fetched before they are needed */
    GIVEN = 16, /* bits that a state gives up at once */
    MOST_HELD = 56, /* bits that may join those which are left of a byte */
    /* From one code to the next, in places. */
    CODE_PLACES = sizeof(tit_ans_code) / sizeof(uint16_t),
};

static_assert(CODE_PLACES == TIT_LANE_TOKENS * 24, "places of a code are found from its first symbol with two shifts");

bool tit_symbol_lanes_open(tit_symbol_lanes *lanes, const tit_codes *codes) {
    /* What stands for a symbol that never comes keeps idle lanes within the places. */
    static const tit_lane_symbol none = {.reciprocal = 1U << (32 - TIT_ANS_LOG_SCALE),
                                         .rest = TIT_ANS_SCALE << FREQ_AT};
    lanes->symbols = tit_new((size_t)codes->count * TIT_LANE_TOKENS * sizeof *lanes->symbols);
    if (lanes->symbols == NULL) {
        return false;
    }
    lanes->places = codes->codes[0].places;
    for (uint32_t i = 0; i < TIT_MAX_CONTEXTS; ++i) {
        lanes->start_of[i] = (uint32_t)codes->map[i] * TIT_LANE_TOKENS;
    }
    for (uint32_t k = 0; k < codes->count; ++k) {
        for (uint32_t t = 0; t < TIT_LANE_TOKENS; ++t) {
            const tit_ans_symbol *s = &codes->codes[k].symbols[t];
            const uint32_t reciprocal = (s->freq > 1U) ? (uint32_t)((UINT64_C(1) << 32U) / s->freq) : UINT32_MAX;
            lanes->symbols[(size_t)k * TIT_LANE_TOKENS + t] =
                (s->freq == 0U) ? none
                                : (tit_lane_symbol){.reciprocal = reciprocal, .rest = s->freq << FREQ_AT | s->first};
        }
    }
    return true;
}

void tit_symbol_lanes_close(tit_symbol_lanes *lanes) {
    tit_drop(lanes->symbols);
    lanes->symbols = NULL;
}

/* Turns rows of eight into columns. */
TIT_AVX2 static inline void turn(__m256i v[LANES]) {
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

/* What a symbol of each lane puts. */
typedef struct put_bits {
    __m256i values;
    __m256i counts;
} put_bits;

/*
 * Takes a symbol into each state. The quotient by a reciprocal that is rounded down may be one too small, which the
 * rest then shows.
 */
TIT_AVX2 static inline put_bits put_one(const tit_symbol_lanes *l, __m256i extra, __m256i tag, __m256i *states) {
    const __m256i byte = _mm256_set1_epi32(0xFF);
    const __m256i context = _mm256_srli_epi32(tag, TIT_CONTEXT_SHIFT);
    const __m256i token = _mm256_and_si256(_mm256_srli_epi32(tag, TIT_TOKEN_SHIFT), byte);
    const __m256i start = _mm256_i32gather_epi32((const int *)(const void *)l->start_of, context, 4);
    const __m256i index = _mm256_or_si256(start, token);
    const __m256i reciprocal = _mm256_i32gather_epi32((const int *)(const void *)&l->symbols->reciprocal, index, 8);
    const __m256i symbol = _mm256_i32gather_epi32((const int *)(const void *)&l->symbols->rest, index, 8);
    const __m256i freq = _mm256_srli_epi32(symbol, FREQ_AT);
    const __m256i code = _mm256_add_epi32(_mm256_slli_epi32(start, 4), _mm256_slli_epi32(start, 3));
    const __m256i first = _mm256_add_epi32(code, _mm256_and_si256(symbol, _mm256_set1_epi32(TIT_ANS_SCALE - 1)));

    const __m256i ones = _mm256_set1_epi32(-1);
    const __m256i before = *states;
    const __m256i keeps = _mm256_cmpgt_epi32(freq, _mm256_srli_epi32(before, 32 - TIT_ANS_LOG_SCALE));
    const __m256i given = _mm256_andnot_si256(keeps, _mm256_set1_epi32(GIVEN));
    const __m256i state = _mm256_srlv_epi32(before, given);
    const __m256i even = _mm256_srli_epi64(_mm256_mul_epu32(state, reciprocal), 32);
    const __m256i odd = _mm256_mul_epu32(_mm256_srli_epi64(state, 32), _mm256_srli_epi64(reciprocal, 32));
    const __m256i turns = _mm256_blend_epi32(even, odd, 0xAA);
    const __m256i left =
        _mm256_and_si256(_mm256_sub_epi32(state, _mm256_mullo_epi16(turns, freq)), _mm256_set1_epi32(UINT16_MAX));
    const __m256i rest = _mm256_min_epu32(left, _mm256_sub_epi32(left, freq));
    const __m256i too_few = _mm256_cmpgt_epi32(freq, left);
    const __m256i all_turns = _mm256_add_epi32(_mm256_sub_epi32(turns, ones), too_few);
    const __m256i place =
        _mm256_i32gather_epi32((const int *)(const void *)l->places, _mm256_add_epi32(first, rest), 2);
    *states = _mm256_or_si256(_mm256_slli_epi32(all_turns, TIT_ANS_LOG_SCALE),
                              _mm256_and_si256(place, _mm256_set1_epi32(TIT_ANS_SCALE - 1)));

    const __m256i kept = _mm256_andnot_si256(_mm256_sllv_epi32(ones, given), before);
    return (put_bits){
        .values = _mm256_or_si256(_mm256_sllv_epi32(extra, given), kept),
        .counts = _mm256_add_epi32(_mm256_and_si256(tag, byte), given),
    };
}

TIT_AVX2 static inline __attribute__((always_inline)) void add_word(tit_tail *t, uint64_t bits, uint64_t count) {
    t->bits = t->bits << count | bits;
    const uint64_t held = t->count + count;
    const uint64_t word = t->bits << (63U - held) << 1U;
    memcpy(t->at - sizeof word, &word, sizeof word);
    t->at -= held >> 3U;
    t->count = (uint32_t)(held & 7U);
}

/*
 * Appends what eight symbols of a stream put, that of the last one first. Mostly four of them fit a word. A symbol with
 * more than 16 extra bits may put more than the 32 that its lane holds, so those bits are then taken from the symbol.
 */
TIT_AVX2 static inline void join(tit_tail *t, const tit_symbol *symbols, __m256i values, __m256i counts) {
    const __m256i low_half = _mm256_set1_epi64x(UINT32_MAX);
    const __m256i low_counts = _mm256_and_si256(counts, low_half);
    const __m256i pairs = _mm256_or_si256(_mm256_and_si256(values, low_half),
                                          _mm256_sllv_epi64(_mm256_srli_epi64(values, 32), low_counts));
    const __m256i pair_counts = _mm256_add_epi64(low_counts, _mm256_srli_epi64(counts, 32));
    const __m256i fours = _mm256_or_si256(pairs, _mm256_sllv_epi64(_mm256_unpackhi_epi64(pairs, pairs), pair_counts));
    const __m256i four_counts = _mm256_add_epi64(pair_counts, _mm256_unpackhi_epi64(pair_counts, pair_counts));
    const uint64_t high_count = (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(four_counts, 1));
    const uint64_t low_count = (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(four_counts));
    const __m256i is_cut = _mm256_cmpgt_epi32(counts, _mm256_set1_epi32(32));
    if (high_count <= MOST_HELD && low_count <= MOST_HELD && _mm256_testz_si256(is_cut, is_cut) != 0) {
        add_word(t, (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(fours, 1)), high_count);
        add_word(t, (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(fours)), low_count);
        return;
    }
    uint32_t value[LANES];
    uint32_t count[LANES];
    _mm256_storeu_si256((__m256i *)(void *)value, values);
    _mm256_storeu_si256((__m256i *)(void *)count, counts);
    for (uint32_t k = LANES; k-- > 0U;) {
        const uint32_t given = count[k] - tit_symbol_bits(symbols[k]);
        add_word(t, (uint64_t)symbols[k].extra << given | (value[k] & ((1U << given) - 1U)), count[k]);
    }
}

/* Writes eight symbols of each stream, those from items on. */
TIT_AVX2 static inline void put_eight(const tit_symbol_lanes *l, const tit_symbol *const items[LANES], size_t at,
                                      __m256i *states, tit_tail *const tails[LANES]) {
    enum { HALF = LANES / 2 }; /* symbols of a stream in a vector */
    __m256i values[LANES];
    __m256i counts[LANES];
    for (uint32_t i = 0; i < LANES; ++i) { /* far more than the nearest caches hold, and too many lists to foresee */
        _mm_prefetch((const void *)((uintptr_t)(items[i] + at) - AHEAD), _MM_HINT_T0);
    }
    for (uint32_t half = 2; half-- > 0U;) {
        __m256i v[LANES];
        for (uint32_t i = 0; i < LANES; ++i) {
            v[i] = _mm256_loadu_si256((const __m256i *)(const void *)(items[i] + at + (size_t)half * HALF));
        }
        turn(v);
        for (uint32_t k = HALF; k-- > 0U;) {
            const put_bits p = put_one(l, v[2U * k], v[2U * k + 1U], states);
            values[half * HALF + k] = p.values;
            counts[half * HALF + k] = p.counts;
        }
    }
    turn(values);
    turn(counts);
    for (uint32_t i = 0; i < LANES; ++i) {
        join(tails[i], items[i] + at, values[i], counts[i]);
    }
}

TIT_AVX2 static void put_lanes(const tit_symbol_lanes *lanes, tit_stream_end *const streams[LANES], size_t count) {
    static const tit_symbol nothing[LANES];
    uint8_t unused[LANES][4U * sizeof(uint64_t)]; /* what idle lanes write over and over */
    uint32_t each[LANES];
    tit_tail idle[LANES];
    tit_tail *tails[LANES];
    const tit_symbol *items[LANES];
    bool is_idle = false;
    for (uint32_t i = 0; i < LANES; ++i) {
        tit_stream_end *s = streams[i];
        idle[i] = (tit_tail){.at = unused[i] + sizeof unused[i], .state = TIT_ANS_INITIAL};
        tails[i] = (s != NULL) ? &s->tail : &idle[i];
        each[i] = tails[i]->state;
        is_idle = is_idle || s == NULL;
        items[i] = nothing;
        if (s != NULL) {
            s->left -= count;
            items[i] = s->items + s->left;
        }
    }
    __m256i states = _mm256_loadu_si256((const __m256i *)(const void *)each);
    for (size_t at = count; at > 0U;) {
        at -= LANES;
        const tit_symbol *from[LANES];
        for (uint32_t i = 0; is_idle && i < LANES; ++i) {
            from[i] = items[i] + ((streams[i] != NULL) ? at : 0U);
            idle[i].at = unused[i] + sizeof unused[i];
        }
        put_eight(lanes, is_idle ? from : items, is_idle ? 0U : at, &states, tails);
    }
    _mm256_storeu_si256((__m256i *)(void *)each, states);
    for (uint32_t i = 0; i < LANES; ++i) {
        tails[i]->state = each[i];
    }
}

void tit_symbol_lanes_put(const tit_symbol_lanes *lanes, tit_stream_end *const streams[TIT_SYMBOL_LANES],
                          size_t count) {
    put_lanes(lanes, streams, count);
}

#endif
