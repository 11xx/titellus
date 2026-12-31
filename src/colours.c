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

/* Colours that are still to be placed, side by side, and the one that was placed last. */
typedef struct chain {
    int32_t channels[CHANNELS][CHAINED];
    int32_t last[CHANNELS];
} chain;

static void split_colour(uint32_t value, uint32_t bits, int32_t channels[CHANNELS]) {
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        const uint32_t channel = (uint32_t)((uint64_t)value >> (c * bits)) & ((1U << bits) - 1U);
        channels[c] = (bits == 9U && channel > 255U) ? (int32_t)channel - 512 : (int32_t)channel;
    }
}

/* The place of the colour that is nearest to the last one. */
static inline __attribute__((always_inline)) uint32_t find_near(const chain *c, uint32_t count) {
    uint32_t least = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t a = c->channels[0][i] - c->last[0];
        const int32_t b = c->channels[1][i] - c->last[1];
        const int32_t d = c->channels[2][i] - c->last[2];
        const int32_t e = c->channels[3][i] - c->last[3];
        const uint32_t key = (uint32_t)(a * a + b * b + d * d + e * e) << PLACE_BITS | i;
        least = (key < least) ? key : least;
    }
    return least % CHAINED;
}

#if TIT_X86
TIT_AVX2 static uint32_t find_near_avx2(const chain *c, uint32_t count) {
    return find_near(c, count);
}
#endif

/* Orders colours, whose numbers the keys hold, so that each one is near to the one before it, and the first to start. */
static void chain_colours(chain *c, uint64_t *keys, uint32_t count, const uint32_t *values, uint32_t bits,
                          uint32_t start) {
    uint32_t numbers[CHAINED];
    split_colour(start, bits, c->last);
    for (uint32_t i = 0; i < count; ++i) {
        int32_t channels[CHANNELS];
        numbers[i] = (uint32_t)keys[i];
        split_colour(values[numbers[i]], bits, channels);
        for (uint32_t k = 0; k < CHANNELS; ++k) {
            c->channels[k][i] = channels[k];
        }
    }
    const bool is_fast = tit_cpu_has_avx2();
    for (uint32_t left = count; left > 0U; --left) {
#if TIT_X86
        const uint32_t near = is_fast ? find_near_avx2(c, left) : find_near(c, left);
#else
        (void)is_fast;
        const uint32_t near = find_near(c, left);
#endif
        keys[count - left] = numbers[near];
        numbers[near] = numbers[left - 1U];
        for (uint32_t k = 0; k < CHANNELS; ++k) {
            c->last[k] = c->channels[k][near];
            c->channels[k][near] = c->channels[k][left - 1U];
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
