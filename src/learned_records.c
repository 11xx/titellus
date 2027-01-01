#include "learned_records.h"

#if TIT_ARM

#include <arm_neon.h>

/*
 * Vectors look for the step of a value by halves: five comparisons instead of one with each cut. Sixteen samples are
 * judged by everything that their records hold, which are then written from top to bottom.
 */
enum {
    AT_ONCE = 16, /* samples, and columns of a record in a vector */
    ROUNDS = 4, /* of zips that turn so many rows into columns */
    HALVES = sizeof(tit_learned_record) / AT_ONCE,
    CLASSES_AT = offsetof(tit_learned_record, classes),
    NUMBER_AT = offsetof(tit_learned_record, number),
    LEVELS = 5,
};

static_assert(TIT_LEARNED_CUTS == (1 << LEVELS) - 1 && HALVES == 2, "a full tree of cuts and two vectors");
static_assert(TIT_LEARNED_MOST <= UINT16_MAX && offsetof(tit_learned_record, steps) == 0, "numbers fill two columns");

/* The cuts of a property, those first that are compared first: one, then two, four, eight and sixteen. */
typedef struct cut_tree {
    int16x8_t first;
    uint8x16_t second;
    uint8x16_t third;
    uint8x16_t fourth;
    uint8x16x2_t last;
} cut_tree;

static void plant(const int16_t *cuts, uint32_t count, cut_tree *t) {
    int16_t full[TIT_LEARNED_CUTS];
    int16_t levels[LEVELS][AT_ONCE] = {{0}};
    for (uint32_t i = 0; i < TIT_LEARNED_CUTS; ++i) {
        full[i] = (i < count) ? cuts[i] : (int16_t)INT16_MAX; /* which no value is above */
    }
    for (uint32_t level = 0; level < LEVELS; ++level) {
        const uint32_t step = 1U << (LEVELS - level);
        for (uint32_t i = 0; i < 1U << level; ++i) {
            levels[level][i] = full[i * step + step / 2U - 1U];
        }
    }
    t->first = vdupq_n_s16(levels[0][0]);
    t->second = vreinterpretq_u8_s16(vld1q_s16(levels[1]));
    t->third = vreinterpretq_u8_s16(vld1q_s16(levels[2]));
    t->fourth = vreinterpretq_u8_s16(vld1q_s16(levels[3]));
    t->last.val[0] = vreinterpretq_u8_s16(vld1q_s16(levels[4]));
    t->last.val[1] = vreinterpretq_u8_s16(vld1q_s16(levels[4] + AT_ONCE / 2));
}

/* From the places of the bytes of a cut to those in the next level, where each cut has two behind it. */
static inline uint16x8_t go_down(uint16x8_t places, uint16x8_t is_above) {
    return vaddq_u16(vaddq_u16(places, places), vbslq_u16(is_above, vdupq_n_u16(0x0102), vdupq_n_u16(0xFF00)));
}

static inline uint16x8_t is_above(int16x8_t values, uint8x16_t cuts) {
    return vcgtq_s16(values, vreinterpretq_s16_u8(cuts));
}

/* How many cuts each value is above, in the lower bytes. */
static inline uint8x16_t find_steps(const cut_tree *t, int16x8_t values) {
    const uint16x8_t first = vcgtq_s16(values, t->first);
    uint16x8_t places = vbslq_u16(first, vdupq_n_u16(0x0302), vdupq_n_u16(0x0100));
    places = go_down(places, is_above(values, vqtbl1q_u8(t->second, vreinterpretq_u8_u16(places))));
    places = go_down(places, is_above(values, vqtbl1q_u8(t->third, vreinterpretq_u8_u16(places))));
    places = go_down(places, is_above(values, vqtbl1q_u8(t->fourth, vreinterpretq_u8_u16(places))));
    const uint16x8_t last = is_above(values, vqtbl2q_u8(t->last, vreinterpretq_u8_u16(places)));
    return vreinterpretq_u8_u16(vsubq_u16(places, last));
}

/* Twice the bits of a number and the one behind its highest, which the classes of learned_samples.h are made from. */
static inline uint8x16_t size_of(uint16x8_t numbers) {
    const int16x8_t zeros = vreinterpretq_s16_u16(vclzq_u16(numbers));
    const uint16x8_t top = vshrq_n_u16(vshlq_u16(numbers, zeros), 14);
    return vreinterpretq_u8_u16(vsubq_u16(top, vreinterpretq_u16_s16(vaddq_s16(zeros, zeros))));
}

static inline uint8x16_t find_classes(const uint16_t *numbers) {
    static const uint8_t classes[2 * AT_ONCE] = {0,  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11,
                                                 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15};
    const uint8x16_t sizes =
        vaddq_u8(vuzp1q_u8(size_of(vld1q_u16(numbers)), size_of(vld1q_u16(numbers + AT_ONCE / 2))), vdupq_n_u8(32));
    return vqtbl2q_u8(vld1q_u8_x2(classes), vminq_u8(sizes, vdupq_n_u8(31)));
}

static inline void turn(uint8x16_t v[AT_ONCE]) {
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        uint8x16_t from[AT_ONCE];
        memcpy(from, v, sizeof from);
        for (uint32_t i = 0; i < AT_ONCE / 2; ++i) {
            v[2U * i] = vzip1q_u8(from[i], from[i + AT_ONCE / 2U]);
            v[2U * i + 1U] = vzip2q_u8(from[i], from[i + AT_ONCE / 2U]);
        }
    }
}

void tit_learned_fill_records(tit_learned_samples *s, uint32_t asked) {
    static const uint16_t counting[AT_ONCE / 2] = {0, 1, 2, 3, 4, 5, 6, 7};
    cut_tree trees[TIT_LEARNED_PROPERTIES];
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        plant(s->cuts[p], s->cut_counts[p], &trees[p]);
    }
    for (uint32_t first = 0; first < s->count; first += AT_ONCE) {
        uint8x16_t columns[HALVES * AT_ONCE];
        memset(columns, 0, sizeof columns);
        const int16_t *values = s->values + first;
        for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
            if ((s->properties >> p & 1U) != 0U) {
                columns[p] = vuzp1q_u8(find_steps(&trees[p], vld1q_s16(values)),
                                       find_steps(&trees[p], vld1q_s16(values + AT_ONCE / 2)));
            }
            values += ((asked >> p & 1U) != 0U) ? s->stride : 0U;
        }
        for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
            columns[CLASSES_AT + p] = find_classes(s->numbers + (size_t)p * s->stride + first);
        }
        const uint16x8_t number = vaddq_u16(vdupq_n_u16((uint16_t)first), vld1q_u16(counting));
        const uint8x16_t low = vreinterpretq_u8_u16(number);
        const uint8x16_t high = vreinterpretq_u8_u16(vaddq_u16(number, vdupq_n_u16(AT_ONCE / 2)));
        columns[NUMBER_AT] = vuzp1q_u8(low, high);
        columns[NUMBER_AT + 1] = vuzp2q_u8(low, high);
        uint8_t *to = s->records[first].steps;
        for (uint32_t half = 0; half < HALVES; ++half) {
            turn(columns + (size_t)half * AT_ONCE);
            for (uint32_t i = 0; i < AT_ONCE; ++i) {
                vst1q_u8(to + (size_t)(i * HALVES + half) * AT_ONCE, columns[half * AT_ONCE + i]);
            }
        }
    }
}

#endif
