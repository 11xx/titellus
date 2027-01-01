#include "colours.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"
#include "sort.h"

enum {
    FIRST_BITS = 10,
    ALWAYS_BY_USE = 32, /* places at the front that are never sorted by value */
    MOST_BY_VALUE = 1 << 24, /* whose numbers fit beside a colour in a key; no palette is as large */
    PLACE_BITS = 9,
    CHAINED = 1 << PLACE_BITS, /* colours among which the nearest one is looked for */
    CHANNELS = 4,
};

bool tit_colours_open(tit_colours *c) {
    *c = (tit_colours){.bits = FIRST_BITS};
    c->slots = tit_new_zeroed((size_t)1 << c->bits, sizeof *c->slots);
    c->values = tit_new(((size_t)1 << (c->bits - 2U)) * sizeof *c->values);
    c->uses = tit_new(((size_t)1 << (c->bits - 2U)) * sizeof *c->uses);
    return c->slots != NULL && c->values != NULL && c->uses != NULL;
}

void tit_colours_close(tit_colours *c) {
    tit_drop(c->slots);
    tit_drop(c->values);
    tit_drop(c->uses);
    *c = (tit_colours){0};
}

/*
 * At most a quarter of the slots is in use, so that most values stand where they are looked for first. When memory runs
 * out, the set stays as it is.
 */
static bool enlarge(tit_colours *c) {
    const size_t room = (size_t)1 << (c->bits - 1U);
    uint32_t *values = tit_resize(c->values, room * sizeof *values);
    c->values = (values != NULL) ? values : c->values;
    uint32_t *uses = tit_resize(c->uses, room * sizeof *uses);
    c->uses = (uses != NULL) ? uses : c->uses;
    uint64_t *slots = tit_new_zeroed(room * 4U, sizeof *slots);
    if (values == NULL || uses == NULL || slots == NULL) {
        tit_drop(slots);
        return false;
    }
    tit_drop(c->slots);
    c->slots = slots;
    c->bits += 1U;
    const uint32_t mask = (uint32_t)(room * 4U) - 1U;
    for (uint32_t i = 0; i < c->count; ++i) {
        uint32_t at = tit_colours_slot(c, values[i]);
        while (slots[at] != 0U) {
            at = (at + 1U) & mask;
        }
        slots[at] = (uint64_t)values[i] << 32U | (i + 1U);
    }
    return true;
}

uint32_t tit_colours_search(tit_colours *c, uint32_t value, uint32_t uses) {
    const uint32_t mask = (uint32_t)(((size_t)1 << c->bits) - 1U);
    uint32_t at = tit_colours_slot(c, value);
    for (uint64_t slot = c->slots[at]; slot != 0U; slot = c->slots[at]) {
        if ((uint32_t)(slot >> 32U) == value) {
            const uint32_t i = (uint32_t)slot - 1U;
            c->uses[i] += uses;
            return i;
        }
        at = (at + 1U) & mask;
    }
    if (c->count == (uint32_t)1 << (c->bits - 2U)) {
        return enlarge(c) ? tit_colours_search(c, value, uses) : UINT32_MAX;
    }
    c->slots[at] = (uint64_t)value << 32U | (c->count + 1U);
    c->values[c->count] = value;
    c->uses[c->count] = uses;
    return c->count++;
}

static bool add_row_plain(tit_colours *c, const uint32_t *values, uint32_t count, uint32_t uses, uint16_t *numbers) {
    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = tit_colours_add(c, values[i], uses);
        ok = ok && number != UINT32_MAX;
        numbers[i] = (uint16_t)number;
    }
    return ok;
}

#if TIT_VECTORS

#include "vectors.h"

/* Looks for eight values at once in the slots where they are mostly found. The others are then added in their order. */
TIT_AVX2 static bool add_eight(tit_colours *c, const uint32_t *values, uint32_t uses, uint16_t *numbers) {
    enum { LANES = 8, SWAPPED = 0xD8 /* with the middle quarters in each other's place, as the slots come */ };
    const __m256i value = _mm256_loadu_si256((const __m256i *)(const void *)values);
    const __m256i mixed = _mm256_xor_si256(_mm256_mullo_epi32(value, _mm256_set1_epi32((int32_t)0x9E3779B1U)),
                                           _mm256_srli_epi32(value, 15));
    const __m256i slot = _mm256_srl_epi32(_mm256_mullo_epi32(mixed, _mm256_set1_epi32((int32_t)0x85EBCA77U)),
                                          _mm_cvtsi32_si128((int32_t)(32U - c->bits)));
    const long long *slots = (const long long *)(const void *)c->slots;
    const __m256 low = _mm256_castsi256_ps(_mm256_i32gather_epi64(slots, _mm256_castsi256_si128(slot), 8));
    const __m256 high = _mm256_castsi256_ps(_mm256_i32gather_epi64(slots, _mm256_extracti128_si256(slot, 1), 8));
    const __m256i found = _mm256_castps_si256(_mm256_shuffle_ps(low, high, 0xDD));
    const __m256i above = _mm256_castps_si256(_mm256_shuffle_ps(low, high, 0x88)); /* one more than the numbers */
    const __m256i is_there = _mm256_andnot_si256(_mm256_cmpeq_epi32(above, _mm256_setzero_si256()),
                                                 _mm256_cmpeq_epi32(found, _mm256_permute4x64_epi64(value, SWAPPED)));
    const __m256i number = _mm256_permute4x64_epi64(_mm256_add_epi32(above, _mm256_set1_epi32(-1)), SWAPPED);
    uint32_t all[LANES];
    _mm256_storeu_si256((__m256i *)(void *)all, number);
    const __m256i known = _mm256_permute4x64_epi64(is_there, SWAPPED);
    const uint32_t others = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(known)) ^ 0xFFU;
    for (uint32_t left = others; left != 0U; left &= left - 1U) {
        const uint32_t i = (uint32_t)__builtin_ctz(left);
        all[i] = tit_colours_search(c, values[i], uses);
        if (all[i] == UINT32_MAX) {
            return false;
        }
    }
    for (uint32_t i = 0; i < LANES; ++i) {
        c->uses[all[i]] += ((others >> i & 1U) == 0U) ? uses : 0U;
        numbers[i] = (uint16_t)all[i];
    }
    return true;
}

TIT_AVX2 static bool add_row_avx2(tit_colours *c, const uint32_t *values, uint32_t count, uint32_t uses,
                                  uint16_t *numbers) {
    enum { LANES = 8 };
    uint32_t i = 0;
    bool ok = true;
    for (; ok && i + LANES <= count; i += LANES) {
        ok = add_eight(c, values + i, uses, numbers + i);
    }
    return ok && add_row_plain(c, values + i, count - i, uses, numbers + i);
}

#endif

bool tit_colours_add_row(tit_colours *c, const uint32_t *values, uint32_t count, uint32_t uses, uint16_t *numbers) {
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        return add_row_avx2(c, values, count, uses, numbers);
    }
#endif
    return add_row_plain(c, values, count, uses, numbers);
}

/* Numbers of uses that are told apart, each with up to eight times as many uses as the one before. */
static uint32_t use_class(uint32_t uses) {
    return (uses <= 2U) ? 0U : (32U - (uint32_t)__builtin_clz(uses)) / 3U;
}

/* Red before green before blue, whether a value holds 8 bits a channel or a word's 9. */
static uint64_t colour_key(uint32_t value, uint32_t bits, bool is_swapped) {
    const uint32_t mask = (1U << bits) - 1U;
    const uint32_t red = value >> (is_swapped ? 2U * bits : 0U) & mask;
    const uint32_t green = value >> bits & mask;
    const uint32_t blue = value >> (is_swapped ? 0U : 2U * bits) & mask;
    const uint32_t rest = (uint32_t)((uint64_t)value >> (3U * bits));
    return (uint64_t)rest << 27U | red << 18U | green << 9U | blue;
}

/* Two channels of a colour, side by side as vector instructions take them. */
typedef struct two_channels {
    int16_t of[CHANNELS / 2];
} two_channels;

/* Colours that are still to be placed, and the one that was placed last. */
typedef struct chain {
    two_channels halves[2][CHAINED];
    two_channels last[2];
} chain;

static void split_colour(uint32_t value, uint32_t bits, two_channels halves[2]) {
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        const uint32_t channel = (uint32_t)((uint64_t)value >> (c * bits)) & ((1U << bits) - 1U);
        halves[c / 2U].of[c % 2U] =
            (int16_t)((bits == 9U && channel > 255U) ? (int32_t)channel - 512 : (int32_t)channel);
    }
}

static uint32_t distance(two_channels a, two_channels b) {
    const int32_t first = a.of[0] - b.of[0];
    const int32_t second = a.of[1] - b.of[1];
    return (uint32_t)(first * first + second * second);
}

/* The least of some distances to the last colour, each with the place of a colour below it, from one on. */
static uint32_t find_near_plain(const chain *c, uint32_t from, uint32_t count) {
    uint32_t least = UINT32_MAX;
    for (uint32_t i = from; i < count; ++i) {
        const uint32_t sum = distance(c->halves[0][i], c->last[0]) + distance(c->halves[1][i], c->last[1]);
        const uint32_t key = sum << PLACE_BITS | i;
        least = (key < least) ? key : least;
    }
    return least;
}

#if TIT_VECTORS

/* The squares of both differences of eight colours from the last one, added. */
TIT_AVX2 static inline __m256i distances(const two_channels *colours, two_channels last) {
    int32_t both;
    memcpy(&both, &last, sizeof both);
    const __m256i here = _mm256_loadu_si256((const __m256i *)(const void *)colours);
    const __m256i differences = _mm256_sub_epi16(here, _mm256_set1_epi32(both));
    return _mm256_madd_epi16(differences, differences);
}

TIT_AVX2 static uint32_t find_near_avx2(const chain *c, uint32_t count) {
    enum { LANES = 8 };
    __m256i places = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    __m256i least = _mm256_set1_epi32(-1);
    uint32_t i = 0;
    for (; i + LANES <= count; i += LANES) {
        const __m256i sums =
            _mm256_add_epi32(distances(c->halves[0] + i, c->last[0]), distances(c->halves[1] + i, c->last[1]));
        least = _mm256_min_epu32(least, _mm256_or_si256(_mm256_slli_epi32(sums, PLACE_BITS), places));
        places = _mm256_add_epi32(places, _mm256_set1_epi32(LANES));
    }
    const __m128i four = _mm_min_epu32(_mm256_castsi256_si128(least), _mm256_extracti128_si256(least, 1));
    const __m128i two = _mm_min_epu32(four, _mm_unpackhi_epi64(four, four));
    const uint32_t one = (uint32_t)_mm_cvtsi128_si32(_mm_min_epu32(two, _mm_shuffle_epi32(two, 1)));
    const uint32_t rest = find_near_plain(c, i, count);
    return (one < rest) ? one : rest;
}

#endif

/* The place of the colour that is nearest to the last one. */
static uint32_t find_near(const chain *c, uint32_t count) {
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        return find_near_avx2(c, count) % CHAINED;
    }
#endif
    return find_near_plain(c, 0U, count) % CHAINED;
}

/* Orders colours, whose numbers the keys hold, so that each is near to the one before it, and the first to start. */
static void chain_colours(chain *c, uint64_t *keys, uint32_t count, const uint32_t *values, uint32_t bits,
                          uint32_t start) {
    uint32_t numbers[CHAINED];
    split_colour(start, bits, c->last);
    for (uint32_t i = 0; i < count; ++i) {
        two_channels halves[2];
        numbers[i] = (uint32_t)keys[i];
        split_colour(values[numbers[i]], bits, halves);
        c->halves[0][i] = halves[0];
        c->halves[1][i] = halves[1];
    }
    for (uint32_t left = count; left > 0U; --left) {
        const uint32_t near = find_near(c, left);
        keys[count - left] = numbers[near];
        numbers[near] = numbers[left - 1U];
        for (uint32_t k = 0; k < 2U; ++k) {
            c->last[k] = c->halves[k][near];
            c->halves[k][near] = c->halves[k][left - 1U];
        }
    }
}

bool tit_rank_colours(const uint32_t *values, const uint32_t *uses, uint32_t count, uint32_t bits, bool is_swapped,
                      uint32_t *rank) {
    uint64_t *keys = tit_new((2U * (size_t)count + 1U) * sizeof *keys);
    chain *near = tit_new(sizeof *near);
    if (keys == NULL || near == NULL) {
        tit_drop(keys);
        tit_drop(near);
        return false;
    }
    uint64_t *scratch = keys + count;
    for (uint32_t i = 0; i < count; ++i) {
        keys[i] = (uint64_t)~uses[i] << 32U | i;
    }
    tit_sort_keys(keys, scratch, count, 32U, 64U);
    uint32_t first = (count < ALWAYS_BY_USE || count > MOST_BY_VALUE) ? count : ALWAYS_BY_USE;
    while (first < count) {
        const uint32_t class = use_class(uses[(uint32_t)keys[first]]);
        uint32_t end = first;
        for (; end < count && use_class(uses[(uint32_t)keys[end]]) == class; ++end) {
            const uint32_t i = (uint32_t)keys[end];
            keys[end] = colour_key(values[i], bits, is_swapped) << 24U | i;
        }
        tit_sort_keys(keys + first, scratch, end - first, 24U, 60U);
        for (uint32_t k = first; k < end; ++k) {
            keys[k] &= 0xFFFFFFU;
        }
        for (uint32_t start = (uint32_t)keys[0]; first < end;) {
            const uint32_t chained = (end - first < CHAINED) ? end - first : CHAINED;
            chain_colours(near, keys + first, chained, values, bits, values[start]);
            first += chained;
            start = (uint32_t)keys[first - 1U];
        }
    }
    for (uint32_t k = 0; k < count; ++k) {
        rank[(uint32_t)keys[k]] = k;
    }
    tit_drop(near);
    tit_drop(keys);
    return true;
}
