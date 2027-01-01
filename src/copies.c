#include "copies.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"

enum {
    HASH_BITS = 13,
    WIDE_BITS = 15,
    PROBE = 4, /* numbers that a candidate has to share */
    NEAR = 120, /* codes for small steps */
    NEAR_ROWS = 8,
    NEAR_COLUMNS = 8,
    ENTIRE = 256, /* copies as long as this are taken without a look at the next number */
};

static uint32_t floor_log2(uint32_t v) {
    return 31U - (uint32_t)__builtin_clz(v);
}

static const uint32_t mix[PROBE + 1] = {0x9E3779B1U, 0x85EBCA77U, 0xC2B2AE3DU, 0x27D4EB2FU, 0x2545F491U};

/* The hashes of the first PROBE numbers from each place on. */
static void find_hashes(const uint32_t *v, uint32_t from, uint32_t end, uint16_t *hashes, uint32_t bits) {
    for (uint32_t i = from; i < end; ++i) {
        const uint32_t h = (v[i] * mix[0]) ^ (v[i + 1U] * mix[1]) ^ (v[i + 2U] * mix[2]) ^ (v[i + 3U] * mix[3]);
        hashes[i] = (uint16_t)((h ^ h >> 15U) * mix[PROBE] >> (32U - bits));
    }
}

/* What copies are looked for in, and what is known of it so far. */
typedef struct copy_search {
    const uint32_t *numbers;
    const uint32_t *spent;
    uint32_t count;
    uint32_t end; /* no copy begins from here on */
    uint32_t bits;
    uint32_t base; /* price of a copy besides its distance and length */
    uint32_t least; /* price of the first numbers that makes a search worth it */
    uint32_t *heads; /* one more than the last place of each hash, or 0 */
    uint16_t *hashes; /* of the numbers from each place on */
} copy_search;

/* How many numbers from here on are the same as those from an earlier place on; the first PROBE of them are. */
static inline __attribute__((always_inline)) uint32_t match_length(const copy_search *s, uint32_t from, uint32_t at) {
    uint32_t length = PROBE;
    while (at + length + 1U < s->count && memcmp(s->numbers + from + length, s->numbers + at + length, 8U) == 0) {
        length += 2U;
    }
    return (at + length < s->count && s->numbers[from + length] == s->numbers[at + length]) ? length + 1U : length;
}

/* What a copy saves that starts here, from the last place with the same hash, which becomes this one. */
static inline __attribute__((always_inline)) int32_t find_copy(const copy_search *s, uint32_t at, tit_copy *copy) {
    uint32_t *head = &s->heads[s->hashes[at]];
    const uint32_t candidate = *head;
    *head = at + 1U;
    if (candidate == 0U || memcmp(s->numbers + candidate - 1U, s->numbers + at, PROBE * sizeof *s->numbers) != 0) {
        return 0;
    }
    const uint32_t from = candidate - 1U;
    const uint32_t length = match_length(s, from, at);
    const uint32_t distance = at - from;
    const uint32_t cost = s->base + (floor_log2(distance) * 3U / 4U + floor_log2(length) / 2U) * (uint32_t)TIT_COST_BIT;
    *copy = (tit_copy){.at = at, .length = length, .distance = distance};
    return (int32_t)(s->spent[at + length] - s->spent[at]) - (int32_t)cost;
}

/* The next place, from this one on, whose first numbers cost enough to be worth a search, or end. */
static inline uint32_t skip_cheap(const uint32_t *spent, uint32_t at, uint32_t end, uint32_t least) {
    while (at < end && spent[at + PROBE] - spent[at] < least) {
        at += 1U;
    }
    return at;
}

#if TIT_VECTORS

#include "vectors.h"

/* The same, eight places at a time. */
TIT_AVX2 static inline uint32_t skip_cheap_avx2(const uint32_t *spent, uint32_t at, uint32_t end, uint32_t least) {
    const __m256i less = _mm256_set1_epi32((int32_t)least - 1);
    for (; at + 8U <= end; at += 8U) {
        const __m256i before = _mm256_loadu_si256((const __m256i *)(const void *)(spent + at));
        const __m256i behind = _mm256_loadu_si256((const __m256i *)(const void *)(spent + at + PROBE));
        const __m256i is_worth = _mm256_cmpgt_epi32(_mm256_sub_epi32(behind, before), less);
        const uint32_t mask = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(is_worth));
        if (mask != 0U) {
            return at + (uint32_t)__builtin_ctz(mask);
        }
    }
    return skip_cheap(spent, at, end, least);
}

TIT_AVX2 static void find_hashes_avx2(const uint32_t *v, uint32_t end, uint16_t *hashes, uint32_t bits) {
    uint32_t i = 0;
    for (; i + 8U <= end; i += 8U) {
        __m256i h = _mm256_setzero_si256();
        for (uint32_t k = 0; k < PROBE; ++k) {
            const __m256i numbers = _mm256_loadu_si256((const __m256i *)(const void *)(v + i + k));
            h = _mm256_xor_si256(h, _mm256_mullo_epi32(numbers, _mm256_set1_epi32((int32_t)mix[k])));
        }
        h = _mm256_xor_si256(h, _mm256_srli_epi32(h, 15));
        h = _mm256_srli_epi32(_mm256_mullo_epi32(h, _mm256_set1_epi32((int32_t)mix[PROBE])), 32 - (int)bits);
        const __m128i narrow = _mm_packus_epi32(_mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1));
        _mm_storeu_si128((__m128i *)(void *)(hashes + i), narrow);
    }
    find_hashes(v, i, end, hashes, bits);
}

#endif

static bool add_copy(tit_copies *copies, const tit_copy *copy) {
    tit_copy *grown = tit_grow(copies->items, &copies->capacity, copies->count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    copies->items = grown;
    grown[copies->count++] = *copy;
    return true;
}

typedef uint32_t (*skipper)(const uint32_t *spent, uint32_t at, uint32_t end, uint32_t least);

static inline __attribute__((always_inline)) bool find_copies(const copy_search *s, tit_copies *copies, skipper skip) {
    const uint32_t end = s->end;
    for (uint32_t at = skip(s->spent, 0U, end, s->least); at < end; at = skip(s->spent, at, end, s->least)) {
        tit_copy copy = {0};
        int32_t saved = find_copy(s, at, &copy);
        if (saved <= 0) {
            at += 1U;
            continue;
        }
        uint32_t seen = at;
        while (copy.length < ENTIRE && copy.at + 1U < end) {
            tit_copy later = {0};
            seen = copy.at + 1U;
            const int32_t more = find_copy(s, seen, &later);
            if (more <= saved) {
                break;
            }
            saved = more;
            copy = later;
        }
        if (!add_copy(copies, &copy)) {
            return false;
        }
        at = copy.at + copy.length;
        const uint32_t last = (at < end) ? at : end;
        for (uint32_t i = skip(s->spent, seen + 1U, last, s->least); i < last;
             i = skip(s->spent, i + 1U, last, s->least)) {
            s->heads[s->hashes[i]] = i + 1U;
        }
    }
    return true;
}

#if TIT_VECTORS
TIT_AVX2 static bool find_copies_avx2(const copy_search *s, tit_copies *copies) {
    find_hashes_avx2(s->numbers, s->end, s->hashes, s->bits);
    return find_copies(s, copies, skip_cheap_avx2);
}
#endif

static bool find_copies_plainly(const copy_search *s, tit_copies *copies) {
    find_hashes(s->numbers, 0U, s->end, s->hashes, s->bits);
    return find_copies(s, copies, skip_cheap);
}

bool tit_find_copies(tit_copies *copies, const uint32_t *numbers, const uint32_t *spent, uint32_t count, bool wide) {
    const uint32_t bits = wide ? WIDE_BITS : HASH_BITS;
    const copy_search s = {
        .numbers = numbers,
        .spent = spent,
        .count = count,
        .end = (count > PROBE) ? count - PROBE : 0U,
        .bits = bits,
        .base = (wide ? 14U : 10U) * TIT_COST_BIT,
        .least = (wide ? 5U : 10U) * TIT_COST_BIT,
        .heads = tit_new_zeroed((size_t)1U << bits, sizeof *s.heads),
        .hashes = tit_new((count + 1U) * sizeof *s.hashes),
    };
    if (s.heads == NULL || s.hashes == NULL) {
        tit_drop(s.heads);
        tit_drop(s.hashes);
        return false;
    }
#if TIT_VECTORS
    const bool ok = tit_cpu_has_vectors() ? find_copies_avx2(&s, copies) : find_copies_plainly(&s, copies);
#else
    const bool ok = find_copies_plainly(&s, copies);
#endif
    tit_drop(s.heads);
    tit_drop(s.hashes);
    return ok;
}

/*
 * The codes of small steps, by rows up and then by columns left, from 8 to the right to 8 to the left. 255 stands for a
 * step without one.
 */
static const uint8_t near_codes[NEAR_ROWS][2 * NEAR_COLUMNS + 1] = {
    {255, 255, 255, 255, 255, 255, 255, 255, 255, 1, 5, 13, 23, 39, 55, 73, 96},
    {255, 79, 59, 43, 27, 17, 9, 3, 0, 2, 8, 16, 26, 42, 58, 78, 101},
    {255, 87, 63, 47, 33, 21, 11, 7, 4, 6, 10, 20, 32, 46, 62, 86, 102},
    {255, 91, 71, 53, 38, 29, 19, 15, 12, 14, 18, 28, 37, 52, 70, 90, 105},
    {255, 100, 83, 67, 49, 36, 31, 25, 22, 24, 30, 35, 48, 66, 82, 99, 110},
    {255, 109, 95, 77, 65, 51, 45, 41, 34, 40, 44, 50, 64, 76, 94, 108, 115},
    {255, 114, 104, 93, 81, 69, 61, 57, 54, 56, 60, 68, 80, 92, 103, 113, 118},
    {255, 117, 112, 107, 98, 89, 85, 75, 72, 74, 84, 88, 97, 106, 111, 116, 119},
};

uint32_t tit_distance_code(uint32_t distance, uint32_t width) {
    if (width == 0U) {
        return distance - 1U;
    }
    const uint32_t row = (distance + NEAR_COLUMNS) / width;
    const uint32_t column = distance + NEAR_COLUMNS - row * width;
    if (row < NEAR_ROWS && column <= 2U * NEAR_COLUMNS && near_codes[row][column] < NEAR) {
        return near_codes[row][column];
    }
    return distance + NEAR - 1U;
}
