#ifndef TIT_READ_STREAMS_H
#define TIT_READ_STREAMS_H

#include "cpu.h"
#include "read_frame.h"
#include "watched.h"

/*
 * Reads numbers from eight streams at once, one in each lane of a vector. The streams share their codes, and each lane
 * may take its number in another one of them.
 */
enum {
    TIT_LANES = 8,
};

/* A part of the states of a code, which belongs to one symbol below own_size and to another one from there on. */
typedef struct tit_lane_slot {
    uint32_t own; /* of each symbol: its frequency less one, raw bits, and the least number */
    uint32_t other;
    uint32_t own_size;
    uint32_t other_first; /* added to the place in the slot */
} tit_lane_slot;

#if TIT_X86

#include <immintrin.h>

enum {
    TIT_LANE_BITS = 25, /* that a word holds from any bit of its first byte on */
    TIT_LANE_FREQ_BITS = 12,
    TIT_LANE_RAW_BITS = 4,
    TIT_LANE_COPY = 1 << 15, /* in a number: it is the token of a copy */
};

/* What all lanes read from. */
typedef struct tit_lane_source {
    uint8_t *data; /* all streams one behind the other, each with zeros at its end */
    __m256i stops; /* the last byte of each that a word may be loaded from */
    uint32_t ends[TIT_LANES]; /* in bits */
    const tit_lane_slot *slots;
    uint32_t log_alphabet;
} tit_lane_source;

/* Where each lane stands in its stream. */
typedef struct tit_lane_state {
    __m256i states;
    __m256i places; /* in bits, from the start of the common copy of all streams */
    __m256i outside; /* up to the caller: what tells whether samples had the size that is allowed */
} tit_lane_state;

/* The stream of a group whose front has been read: what is left of it. */
typedef struct tit_lane_stream {
    const uint8_t *data;
    size_t size;
    uint32_t state;
    uint32_t skip; /* bits of the first byte that belong to the front */
} tit_lane_stream;

/* Packs a code for a slot. Copies are only let through where they are asked for, as TIT_LANE_COPY and their token. */
bool tit_lane_pack_code(const tit_codes *codes, uint32_t code, bool copies, tit_lane_slot *slots);

/* What is left behind the state that a reader has come to; false when it has overrun its data. */
bool tit_lane_stream_from(const tit_in *in, uint32_t state, const uint8_t *start, size_t size, tit_lane_stream *s);

/* Copies all streams to one place, which the source has to free, where each has zeros behind its end. */
bool tit_lane_streams_join(tit_guard *guard, const tit_lane_stream *streams, tit_lane_source *source,
                           tit_lane_state *state);

/* Under sanitizers, loops with everything inside them would take minutes to compile. */
#if TIT_WATCHED
#define TIT_LANE_INLINE TIT_AVX2 static inline
#else
#define TIT_LANE_INLINE TIT_AVX2 static inline __attribute__((always_inline))
#endif

TIT_LANE_INLINE __m256i tit_pair(__m256i low, __m256i high) {
    return _mm256_blend_epi16(low, _mm256_slli_epi32(high, 16), 0xAA);
}

/* Numbers of lanes as they are used for addresses. Through memory they cost less than one by one out of the vector. */
TIT_LANE_INLINE void tit_spread(uint32_t at[TIT_LANES], __m256i v) {
    _mm256_store_si256((__m256i *)(void *)at, v);
    __asm__("" : "+m"(*(uint32_t (*)[TIT_LANES])at));
}

/* Eight looks into a table of 32 bits, or at any byte. On Zen 3 single loads beat the gathering instruction. */
TIT_LANE_INLINE __m256i tit_look_up(const void *table, __m256i places, size_t size) {
    const uint8_t *from = table;
    uint32_t at[TIT_LANES] __attribute__((aligned(32)));
    int32_t v[TIT_LANES];
    tit_spread(at, places);
    for (uint32_t i = 0; i < TIT_LANES; ++i) {
        memcpy(&v[i], from + at[i] * size, sizeof v[i]);
    }
    const __m128i low = _mm_setr_epi32(v[0], v[1], v[2], v[3]);
    const __m128i high = _mm_setr_epi32(v[4], v[5], v[6], v[7]);
    return _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
}

/* Slots that the lanes point to, as one vector for each of their fields. */
TIT_LANE_INLINE void tit_load_slots(const uint8_t *const from[TIT_LANES], __m256i fields[4]) {
    __m256i pairs[4];
    for (uint32_t i = 0; i < 4U; ++i) {
        const __m128i low = _mm_loadu_si128((const __m128i *)(const void *)from[i]);
        const __m128i high = _mm_loadu_si128((const __m128i *)(const void *)from[i + 4U]);
        pairs[i] = _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
    }
    const __m256i a = _mm256_unpacklo_epi32(pairs[0], pairs[1]);
    const __m256i b = _mm256_unpackhi_epi32(pairs[0], pairs[1]);
    const __m256i c = _mm256_unpacklo_epi32(pairs[2], pairs[3]);
    const __m256i d = _mm256_unpackhi_epi32(pairs[2], pairs[3]);
    fields[0] = _mm256_unpacklo_epi64(a, c);
    fields[1] = _mm256_unpackhi_epi64(a, c);
    fields[2] = _mm256_unpacklo_epi64(b, d);
    fields[3] = _mm256_unpackhi_epi64(b, d);
}

/* Which slot of a code each state is in. */
TIT_LANE_INLINE __m256i tit_slot_numbers(const tit_lane_source *s, __m256i states) {
    const __m256i place = _mm256_and_si256(states, _mm256_set1_epi32(TIT_ANS_SCALE - 1));
    return _mm256_srl_epi32(place, _mm_cvtsi32_si128(TIT_ANS_LOG_SCALE - (int32_t)s->log_alphabet));
}

TIT_LANE_INLINE __m256i tit_load_bits(const tit_lane_source *s, __m256i places) {
    const __m256i bytes = _mm256_min_epu32(_mm256_srli_epi32(places, 3), s->stops);
    const __m256i words = tit_look_up(s->data, bytes, 1U);
    return _mm256_srlv_epi32(words, _mm256_and_si256(places, _mm256_set1_epi32(7)));
}

/* The fields of the slot that each lane is in, in the code whose slots start at codes. */
TIT_LANE_INLINE void tit_find_slots(const tit_lane_source *s, const tit_lane_state *at, __m256i codes,
                                    __m256i slot[4]) {
    uint32_t places[TIT_LANES] __attribute__((aligned(32)));
    const uint8_t *from[TIT_LANES];
    tit_spread(places, _mm256_slli_epi32(_mm256_add_epi32(codes, tit_slot_numbers(s, at->states)), 4));
    for (uint32_t i = 0; i < TIT_LANES; ++i) {
        from[i] = (const uint8_t *)s->slots + places[i];
    }
    tit_load_slots(from, slot);
}

/*
 * The parts of the next number of each lane, from the fields of the slot that it is in: gives what stands in a slot
 * above the number of raw bits, for which it has raw_field bits, and through the pointers that number and the raw bits.
 */
TIT_LANE_INLINE __m256i tit_take_parts(const tit_lane_source *s, tit_lane_state *at, const __m256i slot[4],
                                       uint32_t raw_field, __m256i *raw_bits, __m256i *rest) {
    const __m256i within = _mm256_and_si256(at->states, _mm256_set1_epi32((TIT_ANS_SCALE >> s->log_alphabet) - 1));
    const __m256i is_own = _mm256_cmpgt_epi32(slot[2], within);
    const __m256i offset = _mm256_add_epi32(within, _mm256_andnot_si256(is_own, slot[3]));
    const __m256i packed = _mm256_blendv_epi8(slot[1], slot[0], is_own);
    const __m256i freq = _mm256_add_epi32(_mm256_and_si256(packed, _mm256_set1_epi32((1 << TIT_LANE_FREQ_BITS) - 1)),
                                          _mm256_set1_epi32(1));
    const __m256i raw =
        _mm256_and_si256(_mm256_srli_epi32(packed, TIT_LANE_FREQ_BITS), _mm256_set1_epi32((1 << raw_field) - 1));
    const __m256i value = _mm256_srli_epi32(packed, (int)(TIT_LANE_FREQ_BITS + raw_field));

    const __m256i states =
        _mm256_add_epi32(_mm256_mullo_epi32(freq, _mm256_srli_epi32(at->states, TIT_ANS_LOG_SCALE)), offset);
    const __m256i is_low = _mm256_cmpeq_epi32(_mm256_srli_epi32(states, 16), _mm256_setzero_si256());
    const __m256i taken = _mm256_and_si256(is_low, _mm256_set1_epi32(16));
    __m256i bits = tit_load_bits(s, at->places);
    at->states = _mm256_blendv_epi8(states, _mm256_blend_epi16(bits, _mm256_slli_epi32(states, 16), 0xAA), is_low);
    const __m256i used = _mm256_add_epi32(taken, raw);
    const __m256i lacks = _mm256_cmpgt_epi32(used, _mm256_set1_epi32(TIT_LANE_BITS));
    bits = _mm256_srlv_epi32(bits, taken);
    if (__builtin_expect(_mm256_testz_si256(lacks, lacks) == 0, 0)) {
        bits = tit_load_bits(s, _mm256_add_epi32(at->places, taken));
    }
    at->places = _mm256_add_epi32(at->places, used);
    const __m256i ones = _mm256_set1_epi32(-1);
    *raw_bits = raw;
    *rest = _mm256_andnot_si256(_mm256_sllv_epi32(ones, raw), bits);
    return value;
}

/* The next number of each lane, from the fields of its slot. Raw bits stand above low_bits others. */
TIT_LANE_INLINE __m256i tit_take_numbers(const tit_lane_source *s, tit_lane_state *at, const __m256i slot[4],
                                         uint32_t low_bits) {
    __m256i raw;
    __m256i rest;
    const __m256i value = tit_take_parts(s, at, slot, TIT_LANE_RAW_BITS, &raw, &rest);
    return _mm256_add_epi32(value, _mm256_slli_epi32(rest, (int)low_bits));
}

/* The same in the code whose slots start at codes. */
TIT_LANE_INLINE __m256i tit_next_numbers(const tit_lane_source *s, tit_lane_state *at, __m256i codes,
                                         uint32_t low_bits) {
    __m256i slot[4];
    tit_find_slots(s, at, codes, slot);
    return tit_take_numbers(s, at, slot, low_bits);
}

TIT_LANE_INLINE __m256i tit_load_lanes(const int16_t *from) {
    return _mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i *)(const void *)from));
}

TIT_LANE_INLINE void tit_store_lanes(int16_t *to, __m256i v) {
    const __m256i packed = _mm256_packs_epi32(v, v);
    _mm_storeu_si128((__m128i *)(void *)to, _mm256_castsi256_si128(_mm256_permute4x64_epi64(packed, 0x08)));
}

/* Lanes with their mask set take over what is reached now; the others stay. */
TIT_LANE_INLINE void tit_keep_lanes(tit_lane_state *kept, const tit_lane_state *now, __m256i ended) {
    kept->states = _mm256_blendv_epi8(kept->states, now->states, ended);
    kept->places = _mm256_blendv_epi8(kept->places, now->places, ended);
    kept->outside = _mm256_blendv_epi8(kept->outside, now->outside, ended);
}

#endif
#endif
