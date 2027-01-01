#include "learned_samples.h"

#include "cpu.h"
#include "learned_look.h"
#include "learned_records.h"
#include "sort.h"

enum {
    FILLED_AT_ONCE = 256, /* records */
    LOOKED_AT = 1024, /* samples, at most, to place the cuts of a property */
    COUNTED = 2048, /* kinds of values, at most, that are counted rather than sorted */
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
        .plain = plain || !tit_cpu_has_vectors(),
    };
    return s->numbers != NULL && s->values != NULL && s->records != NULL;
}

void tit_learned_take(tit_learned_samples *s, tit_learned_look *look, const tit_learned_stretch *stretch, uint32_t at) {
    (s->plain ? collect_plainly : collect_fast)(s, look, stretch, at);
}

/* Some values of a property, each kind once from the least one up. */
typedef struct value_list {
    int16_t values[LOOKED_AT];
    uint16_t uses[LOOKED_AT];
    uint32_t kinds;
    uint32_t count; /* of all uses */
    uint64_t keys[2 * LOOKED_AT]; /* to sort them, where they lie far apart */
} value_list;

static void add_value(value_list *l, int32_t value, uint32_t uses) {
    l->values[l->kinds] = (int16_t)value;
    l->uses[l->kinds++] = (uint16_t)uses;
}

static void list_by_counts(value_list *l, const int16_t *values, uint32_t step, int32_t least, uint32_t range) {
    uint16_t counts[COUNTED] = {0};
    for (uint32_t i = 0; i < l->count; ++i) {
        counts[values[(size_t)i * step] - least] += 1U;
    }
    for (uint32_t i = 0; i < range; ++i) {
        if (counts[i] > 0U) {
            add_value(l, least + (int32_t)i, counts[i]);
        }
    }
}

static void list_by_sorting(value_list *l, const int16_t *values, uint32_t step) {
    for (uint32_t i = 0; i < l->count; ++i) {
        l->keys[i] = (uint64_t)(values[(size_t)i * step] + MIDDLE);
    }
    tit_sort_keys(l->keys, l->keys + l->count, l->count, 0U, 16U);
    for (uint32_t i = 0, next = 0; i < l->count; i = next) {
        while (next < l->count && l->keys[next] == l->keys[i]) {
            next += 1U;
        }
        add_value(l, (int32_t)l->keys[i] - MIDDLE, next - i);
    }
}

/* Lists each so many-th one of some values. */
static void list_values(value_list *l, const int16_t *values, uint32_t count, uint32_t step) {
    int32_t least = INT16_MAX;
    int32_t most = INT16_MIN;
    for (uint32_t i = 0; i < count; i += step) {
        least = (values[i] < least) ? values[i] : least;
        most = (values[i] > most) ? values[i] : most;
    }
    l->kinds = 0;
    l->count = (count + step - 1U) / step;
    if (most - least < COUNTED) {
        list_by_counts(l, values, step, least, (uint32_t)(most - least) + 1U);
    } else {
        list_by_sorting(l, values, step);
    }
}

/* Places the cuts of a property so that about equally many samples lie between two, and common values stand alone. */
static uint32_t place_cuts(const value_list *l, int16_t *cuts) {
    const uint32_t least = (l->kinds <= TIT_LEARNED_CUTS) ? 1U : l->count / (TIT_LEARNED_CUTS / 2U) + 1U;
    uint32_t placed = 0;
    uint32_t between = 0;
    for (uint32_t i = 0; i + 1U < l->kinds; ++i) {
        between += l->uses[i];
        if (between >= least || l->uses[i + 1U] >= least) {
            cuts[placed++] = l->values[i];
            between = 0;
        }
    }
    return placed;
}

/* Places the cuts of a property. Without any there is nothing to ask. */
static void cut_property(tit_learned_samples *s, uint32_t property, const int16_t *values, value_list *list) {
    list_values(list, values, s->count, s->count / LOOKED_AT + 1U);
    const uint32_t cuts = place_cuts(list, s->cuts[property]);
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
    value_list *list = tit_new(sizeof *list);
    if (list == NULL) {
        return false;
    }
    const uint32_t asked = s->properties;
    const int16_t *values = s->values;
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((asked >> p & 1U) != 0U) {
            cut_property(s, p, values, list);
            values += s->stride;
        }
    }
    tit_drop(list);
#if TIT_ARM
    const bool is_filled = !s->plain;
    if (is_filled) {
        tit_learned_fill_records(s, asked);
    }
#else
    const bool is_filled = false;
#endif
    for (uint32_t i = 0; !is_filled && i < s->count; i += FILLED_AT_ONCE) {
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
