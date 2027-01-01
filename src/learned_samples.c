#include "learned_samples.h"

#include "cpu.h"
#include "learned_look.h"
#include "sort.h"

enum {
    FILLED_AT_ONCE = 256, /* records */
    LOOKED_AT = 1024, /* samples, about, to place the cuts of a property */
    MIDDLE = 1 << 15, /* that makes values whole numbers */
    AT_ONCE = 32, /* samples, in two vectors */
};

/* The last number of each class of learned_samples.h but the last one. Larger numbers than 2^15 are cut off there. */
static const int16_t class_ends[TIT_LEARNED_CLASSES - 1] = {0, 1, 2, 3, 5, 7, 11, 15, 23, 31, 47, 63, 127, 255, 1023};

tit_learned_look *tit_learned_open_look(uint32_t widest, uint32_t properties, uint32_t predictors) {
    tit_learned_look *l = tit_new_zeroed(1, sizeof *l);
    if (l != NULL && !tit_open_look(l, widest, properties, predictors)) {
        tit_drop(l);
        return NULL;
    }
    return l;
}

void tit_learned_close_look(tit_learned_look *l) {
    if (l != NULL) {
        tit_drop(l->memory);
    }
    tit_drop(l);
}

static inline __attribute__((always_inline)) void number_row(const int16_t *restrict row, const int16_t *restrict guess,
                                                             uint32_t width, uint16_t *restrict numbers) {
    for (uint32_t x = 0; x < width; ++x) {
        const int16_t off = (int16_t)(row[x] - guess[x]);
        numbers[x] = (uint16_t)((uint16_t)(off * 2) ^ (uint16_t)(off >> 15));
    }
}

static inline __attribute__((always_inline)) void collect(tit_learned_samples *s, tit_learned_look *l,
                                                          const tit_learned_stretch *t, uint32_t at) {
    tit_look_at_row(l, t->plane, t->y);
    int16_t *to = s->values + at;
    for (uint32_t k = 0; k < TIT_LEARNED_PROPERTIES; ++k) {
        if ((s->properties >> k & 1U) != 0U) {
            memcpy(to, l->values[k] + t->x, t->count * sizeof *to);
            to += s->stride;
        }
    }
    for (uint32_t k = 0; k < TIT_LEARNED_PREDICTORS; ++k) {
        number_row(l->here + t->x, l->guesses[k] + t->x, t->count, s->numbers + (size_t)k * s->stride + at);
    }
}

typedef int16_t short_lanes __attribute__((vector_size(AT_ONCE), aligned(sizeof(int16_t))));
typedef uint8_t byte_lanes __attribute__((vector_size(AT_ONCE / 2), aligned(1)));

/* Counts how many of the cuts each value lies above, for a number of values that is filled up to full vectors. */
static inline __attribute__((always_inline)) void find_steps(const int16_t *values, uint32_t count, const int16_t *cuts,
                                                             uint32_t cut_count, uint8_t *steps) {
    enum { LANES = AT_ONCE / 2 };
    for (uint32_t i = 0; i < count; i += AT_ONCE) {
        short_lanes a;
        short_lanes b;
        memcpy(&a, values + i, sizeof a);
        memcpy(&b, values + i + LANES, sizeof b);
        short_lanes a_steps = {0};
        short_lanes b_steps = {0};
        for (uint32_t k = 0; k < cut_count; ++k) {
            const short_lanes cut = cuts[k] - (short_lanes){0};
            a_steps -= a > cut;
            b_steps -= b > cut;
        }
        const byte_lanes a_bytes = __builtin_convertvector(a_steps, byte_lanes);
        const byte_lanes b_bytes = __builtin_convertvector(b_steps, byte_lanes);
        memcpy(steps + i, &a_bytes, sizeof a_bytes);
        memcpy(steps + i + LANES, &b_bytes, sizeof b_bytes);
    }
}

static void collect_plainly(tit_learned_samples *s, tit_learned_look *l, const tit_learned_stretch *t, uint32_t at) {
    collect(s, l, t, at);
}

static void find_steps_plainly(const int16_t *values, uint32_t count, const int16_t *cuts, uint32_t cut_count,
                               uint8_t *steps) {
    find_steps(values, count, cuts, cut_count, steps);
}

#if TIT_X86
TIT_AVX2 static void collect_fast(tit_learned_samples *s, tit_learned_look *l, const tit_learned_stretch *t,
                                  uint32_t at) {
    collect(s, l, t, at);
}

TIT_AVX2 static void find_steps_fast(const int16_t *values, uint32_t count, const int16_t *cuts, uint32_t cut_count,
                                     uint8_t *steps) {
    find_steps(values, count, cuts, cut_count, steps);
}
#else
#define collect_fast collect_plainly
#define find_steps_fast find_steps_plainly
#endif

bool tit_learned_open(tit_learned_samples *s, uint32_t count, uint64_t all, uint32_t properties, bool plain) {
    const uint32_t stride = (count + AT_ONCE - 1U) / AT_ONCE * AT_ONCE;
    *s = (tit_learned_samples){
        .count = count,
        .stride = stride,
        .share = (float)all / (float)count,
        .properties = properties,
        .numbers = tit_new_untouched((size_t)stride * TIT_LEARNED_PREDICTORS * sizeof *s->numbers),
        .values = tit_new_untouched((size_t)stride * (uint32_t)__builtin_popcount(properties) * sizeof *s->values),
        .records = tit_new_untouched((size_t)stride * sizeof *s->records),
        .plain = plain || !tit_cpu_has_avx2(),
    };
    return s->numbers != NULL && s->values != NULL && s->records != NULL;
}

void tit_learned_take(tit_learned_samples *s, tit_learned_look *look, const tit_learned_stretch *stretch, uint32_t at) {
    (s->plain ? collect_plainly : collect_fast)(s, look, stretch, at);
}

/* How many of the sorted keys from this one on are alike. */
static uint32_t alike_from(const uint64_t *keys, uint32_t first, uint32_t count) {
    uint32_t i = first + 1U;
    while (i < count && keys[i] == keys[first]) {
        i += 1U;
    }
    return i - first;
}

/* Places the cuts of a property so that about equally many samples lie between two, and common values stand alone. */
static uint32_t place_cuts(const uint64_t *keys, uint32_t count, int16_t *cuts) {
    uint32_t kinds = 0;
    for (uint32_t i = 0; i < count; i += alike_from(keys, i, count)) {
        kinds += 1U;
    }
    const uint32_t least = (kinds <= TIT_LEARNED_CUTS) ? 1U : count / (TIT_LEARNED_CUTS / 2U) + 1U;
    uint32_t placed = 0;
    uint32_t between = 0;
    for (uint32_t i = 0, alike = alike_from(keys, 0U, count); i + alike < count;) {
        const uint32_t next = alike_from(keys, i + alike, count);
        between += alike;
        if (between >= least || next >= least) {
            cuts[placed++] = (int16_t)((int32_t)keys[i] - MIDDLE);
            between = 0;
        }
        i += alike;
        alike = next;
    }
    return placed;
}

/* Places the cuts of a property. Without any there is nothing to ask. */
static void cut_property(tit_learned_samples *s, uint32_t property, const int16_t *values, uint64_t *keys) {
    const uint32_t step = s->count / LOOKED_AT + 1U;
    uint32_t count = 0;
    for (uint32_t i = 0; i < s->count; i += step) {
        keys[count++] = (uint64_t)(values[i] + MIDDLE);
    }
    tit_sort_keys(keys, keys + count, count, 0U, 16U);
    const uint32_t cuts = place_cuts(keys, count, s->cuts[property]);
    s->cut_counts[property] = (uint8_t)cuts;
    if (cuts == 0U) {
        s->properties &= ~(1U << property);
    }
}

/* Fills in some records, so few that they stay in the nearest cache meanwhile. */
static void fill_records(tit_learned_samples *s, uint32_t asked, uint32_t first, uint32_t count) {
    void (*const find)(const int16_t *, uint32_t, const int16_t *, uint32_t, uint8_t *) =
        s->plain ? find_steps_plainly : find_steps_fast;
    uint8_t levels[FILLED_AT_ONCE];
    int16_t limited[FILLED_AT_ONCE] = {0};
    tit_learned_record *records = s->records + first;
    const int16_t *values = s->values + first;
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((s->properties >> p & 1U) != 0U) {
            find(values, count, s->cuts[p], s->cut_counts[p], levels);
            for (uint32_t i = 0; i < count; ++i) {
                records[i].steps[p] = levels[i];
            }
        }
        values += ((asked >> p & 1U) != 0U) ? s->stride : 0U;
    }
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        const uint16_t *numbers = s->numbers + (size_t)p * s->stride + first;
        for (uint32_t i = 0; i < count; ++i) {
            limited[i] = (int16_t)((numbers[i] > INT16_MAX) ? INT16_MAX : numbers[i]);
        }
        find(limited, count, class_ends, TIT_LEARNED_CLASSES - 1U, levels);
        for (uint32_t i = 0; i < count; ++i) {
            records[i].classes[p] = levels[i];
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        records[i].number = first + i;
    }
}

bool tit_learned_cut(tit_learned_samples *s) {
    uint64_t *keys = tit_new((size_t)2 * (LOOKED_AT + 1) * sizeof *keys);
    if (keys == NULL) {
        return false;
    }
    const uint32_t asked = s->properties;
    const int16_t *values = s->values;
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((asked >> p & 1U) != 0U) {
            cut_property(s, p, values, keys);
            values += s->stride;
        }
    }
    tit_drop(keys);
    for (uint32_t i = 0; i < s->count; i += FILLED_AT_ONCE) {
        fill_records(s, asked, i, (s->count - i < FILLED_AT_ONCE) ? s->count - i : FILLED_AT_ONCE);
    }
    tit_drop(s->values);
    s->values = NULL;
    return true;
}

void tit_learned_close(tit_learned_samples *s) {
    tit_drop(s->numbers);
    tit_drop(s->values);
    tit_drop(s->records);
    *s = (tit_learned_samples){0};
}
