#include "learned_samples.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"
#include "sort.h"

enum {
    LOOKED_AT = 1024, /* samples, about, to place the cuts of a property */
    MIDDLE = 1 << 15, /* that makes values whole numbers */
    AT_ONCE = 32, /* samples, in two vectors */
    PADDING = 32, /* samples around a row */
    COLOURS_BEFORE = TIT_BEFORE, /* the first property that asks about the plane before */
};

/* The last number of each class of learned_samples.h but the last one. Larger numbers than 2^15 are cut off there. */
static const int16_t class_ends[TIT_LEARNED_CLASSES - 1] = {0, 1, 2, 3, 5, 7, 11, 15, 23, 31, 47, 63, 127, 255, 1023};

/* What can be said about a row: the values of properties, and what predictors say of its samples. */
struct tit_learned_look {
    uint32_t properties; /* a bit for each one that is wanted */
    uint32_t predictors;
    int16_t *here; /* the samples, with room around them for the format's stand-ins */
    int16_t *up;
    int16_t *up_up;
    int16_t *values[TIT_LEARNED_PROPERTIES];
    int16_t *guesses[TIT_LEARNED_PREDICTORS];
    int16_t *gradient; /* what it would say of the row at hand */
    void *memory;
};

static bool open_look(tit_learned_look *l, uint32_t widest, uint32_t properties, uint32_t predictors) {
    enum { ROWS = 4 };
    const size_t stride = ((size_t)widest + 3U * PADDING - 1U) / PADDING * PADDING;
    *l = (tit_learned_look){
        .properties = properties,
        .predictors = predictors,
        .memory = tit_new_zeroed((ROWS + TIT_LEARNED_PROPERTIES + TIT_LEARNED_PREDICTORS) * stride, sizeof(int16_t))};
    if (l->memory == NULL) {
        return false;
    }
    int16_t *at = (int16_t *)l->memory + PADDING;
    int16_t **const rows[ROWS] = {&l->here, &l->up, &l->up_up, &l->gradient};
    for (uint32_t i = 0; i < ROWS; ++i, at += stride) {
        *rows[i] = at;
    }
    for (uint32_t i = 0; i < TIT_LEARNED_PROPERTIES; ++i, at += stride) {
        l->values[i] = at;
    }
    for (uint32_t i = 0; i < TIT_LEARNED_PREDICTORS; ++i, at += stride) {
        l->guesses[i] = at;
    }
    return true;
}

tit_learned_look *tit_learned_open_look(uint32_t widest, uint32_t properties, uint32_t predictors) {
    tit_learned_look *l = tit_new_zeroed(1, sizeof *l);
    if (l != NULL && !open_look(l, widest, properties, predictors)) {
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

static inline int16_t size_of(int16_t v) {
    return (int16_t)((v < 0) ? -v : v);
}

static inline int16_t gradient_of(int16_t left, int16_t up, int16_t up_left) {
    const int16_t low = (left < up) ? left : up;
    const int16_t high = (left < up) ? up : left;
    const int16_t sum = (int16_t)(left + up - up_left);
    const int16_t above = (sum > low) ? sum : low;
    return (above < high) ? above : high;
}

/* Where the samples around those of a row stand. */
typedef struct around {
    const int16_t *left;
    const int16_t *up;
    const int16_t *up_left;
    const int16_t *up_right;
    const int16_t *up_up;
} around;

static inline __attribute__((always_inline)) around look_around(tit_learned_look *l, const tit_learned_plane *p,
                                                                uint32_t y) {
    const uint32_t width = p->width;
    const int16_t *row = p->samples + (size_t)y * width;
    memcpy(l->here, row, width * sizeof *row);
    if (y == 0U) {
        const int16_t *left = l->here - 1;
        l->here[-1] = 0;
        return (around){left, left, left, left, left};
    }
    memcpy(l->up, row - width, width * sizeof *row);
    l->here[-1] = l->up[0];
    l->up[-1] = l->up[0];
    l->up[width] = l->up[width - 1U];
    memcpy(l->up_up, (y > 1U) ? row - 2U * (size_t)width : l->up, width * sizeof *row);
    return (around){l->here - 1, l->up, l->up - 1, l->up + 1, l->up_up};
}

/* For a property that is wanted, fills in its values. */
#define FILL(property, value)                                                                                          \
    if ((l->properties >> (property) & 1U) != 0U) {                                                                    \
        int16_t *restrict to = l->values[property];                                                                    \
        for (uint32_t x = 0; x < width; ++x) {                                                                         \
            to[x] = (int16_t)(value);                                                                                  \
        }                                                                                                              \
    }

#define GUESS(predictor, value)                                                                                        \
    if ((l->predictors >> (predictor) & 1U) != 0U) {                                                                   \
        int16_t *restrict to = l->guesses[predictor];                                                                  \
        for (uint32_t x = 0; x < width; ++x) {                                                                         \
            to[x] = (int16_t)(value);                                                                                  \
        }                                                                                                              \
    }

static inline
    __attribute__((always_inline)) void look_at_row(tit_learned_look *l, const tit_learned_plane *p, uint32_t y) {
    const uint32_t width = p->width;
    if ((l->properties >> COLOURS_BEFORE & 15U) != 0U) {
        if (p->has_before) {
            const around b = look_around(l, p - 1, y);
            for (uint32_t x = 0; x < width; ++x) {
                l->gradient[x] = (int16_t)(l->here[x] - gradient_of(b.left[x], b.up[x], b.up_left[x]));
            }
        } else {
            memset(l->here, 0, width * sizeof *l->here);
            memset(l->gradient, 0, width * sizeof *l->gradient);
        }
        FILL(COLOURS_BEFORE, size_of(l->here[x]))
        FILL(COLOURS_BEFORE + 1, l->here[x])
        FILL(COLOURS_BEFORE + 2, size_of(l->gradient[x]))
        FILL(COLOURS_BEFORE + 3, l->gradient[x])
    }
    const around a = look_around(l, p, y);
    for (uint32_t x = 0; x < width; ++x) {
        l->gradient[x] = (int16_t)(a.left[x] + a.up[x] - a.up_left[x]);
    }
    l->gradient[-1] = 0;
    FILL(TIT_CHANNEL, p->channel)
    FILL(TIT_ROW, y)
    FILL(TIT_COLUMN, x)
    FILL(TIT_UP_SIZE, size_of(a.up[x]))
    FILL(TIT_LEFT_SIZE, size_of(a.left[x]))
    FILL(TIT_UP, a.up[x])
    FILL(TIT_LEFT, a.left[x])
    FILL(TIT_LEFT_LESS_GUESS, a.left[x] - l->gradient[(ptrdiff_t)x - 1])
    FILL(TIT_GRADIENT, l->gradient[x])
    FILL(TIT_LEFT_SLOPE, a.left[x] - a.up_left[x])
    FILL(TIT_UP_SLOPE, a.up_left[x] - a.up[x])
    FILL(TIT_RIGHT_SLOPE, a.up[x] - a.up_right[x])
    FILL(TIT_UPPER_SLOPE, a.up[x] - a.up_up[x])
    FILL(TIT_OUTER_SLOPE, a.left[x] - a.left[(ptrdiff_t)x - 1])
    l->values[TIT_OUTER_SLOPE][0] = 0;
    l->values[TIT_OUTER_SLOPE][1] = 0;
    GUESS(TIT_PREDICT_ZERO, 0)
    GUESS(TIT_PREDICT_LEFT, a.left[x])
    GUESS(TIT_PREDICT_UP, a.up[x])
    GUESS(TIT_PREDICT_MEAN, (a.left[x] + a.up[x]) / 2)
    GUESS(TIT_PREDICT_SELECT,
          (size_of((int16_t)(a.up[x] - a.up_left[x])) < size_of((int16_t)(a.left[x] - a.up_left[x]))) ? a.left[x]
                                                                                                      : a.up[x])
    GUESS(TIT_PREDICT_GRADIENT, gradient_of(a.left[x], a.up[x], a.up_left[x]))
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
    look_at_row(l, t->plane, t->y);
    for (uint32_t k = 0; k < TIT_LEARNED_PROPERTIES; ++k) {
        if ((l->properties >> k & 1U) != 0U) {
            memcpy(s->values + (size_t)k * s->stride + at, l->values[k] + t->x, t->count * sizeof *s->values);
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
        .numbers = tit_new((size_t)stride * TIT_LEARNED_PREDICTORS * sizeof *s->numbers),
        .values = tit_new((size_t)stride * TIT_LEARNED_PROPERTIES * sizeof *s->values),
        .records = tit_new_zeroed(stride, sizeof *s->records),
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

static void cut_property(tit_learned_samples *s, uint32_t property, uint64_t *keys, uint8_t *levels) {
    const int16_t *values = s->values + (size_t)property * s->stride;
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
        return;
    }
    (s->plain ? find_steps_plainly : find_steps_fast)(values, s->count, s->cuts[property], cuts, levels);
    for (uint32_t i = 0; i < s->count; ++i) {
        s->records[i].steps[property] = levels[i];
    }
}

/* Classes what a predictor leaves. The memory of the first property is free by then. */
static void class_numbers(tit_learned_samples *s, uint32_t predictor, uint8_t *levels) {
    const uint16_t *numbers = s->numbers + (size_t)predictor * s->stride;
    int16_t *limited = s->values;
    for (uint32_t i = 0; i < s->count; ++i) {
        limited[i] = (int16_t)((numbers[i] > INT16_MAX) ? INT16_MAX : numbers[i]);
    }
    (s->plain ? find_steps_plainly : find_steps_fast)(limited, s->count, class_ends, TIT_LEARNED_CLASSES - 1U, levels);
    for (uint32_t i = 0; i < s->count; ++i) {
        s->records[i].classes[predictor] = levels[i];
    }
}

bool tit_learned_cut(tit_learned_samples *s) {
    uint64_t *keys = tit_new((size_t)2 * (LOOKED_AT + 1) * sizeof *keys);
    uint8_t *levels = tit_new(s->stride);
    const bool ok = keys != NULL && levels != NULL;
    for (uint32_t p = 0; ok && p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((s->properties >> p & 1U) != 0U) {
            cut_property(s, p, keys, levels);
        }
    }
    for (uint32_t p = 0; ok && p < TIT_LEARNED_PREDICTORS; ++p) {
        class_numbers(s, p, levels);
    }
    for (uint32_t i = 0; ok && i < s->count; ++i) {
        s->records[i].number = i;
    }
    tit_drop(keys);
    tit_drop(levels);
    return ok;
}

void tit_learned_close(tit_learned_samples *s) {
    tit_drop(s->numbers);
    tit_drop(s->values);
    tit_drop(s->records);
    *s = (tit_learned_samples){0};
}

/*
 * A walk without steps: each answer to a question leaves only the leaves on one side of it. What all answers leave, a
 * bit for each leaf, begins with the leaf that a sample ends in. The answers to all questions about a property follow
 * from how many of its thresholds the value lies above.
 */
enum { WORDS = 4 };

typedef uint64_t leaf_set __attribute__((vector_size(WORDS * sizeof(uint64_t)), aligned(sizeof(uint64_t))));

typedef struct walk_property {
    uint32_t property;
    uint32_t cut_count;
    int16_t cuts[TIT_LEARNED_CUTS];
    leaf_set left[TIT_LEARNED_CUTS + 1]; /* leaves, for each number of cuts below a value */
} walk_property;

typedef struct walk_leaf {
    int16_t offset;
    uint16_t predictor;
} walk_leaf;

struct tit_learned_walk {
    walk_property properties[TIT_LEARNED_PROPERTIES];
    uint32_t count; /* of them */
    walk_leaf leaves[WORDS * 64];
    tit_learned_look look;
    uint8_t *steps; /* of the row at hand for each property, */
    size_t stride; /* so far apart */
    bool plain;
};

/* Notes what each question under a node leaves, and returns how many leaves there are before the next node. */
static uint32_t note_node(tit_learned_walk *w, const tit_tree *tree, uint32_t node, uint32_t first) {
    const tit_node *n = &tree->nodes[node];
    if (n->property == TIT_LEAF) {
        w->leaves[first] = (walk_leaf){.offset = (int16_t)n->data.leaf.offset, .predictor = n->data.leaf.predictor};
        w->look.predictors |= 1U << n->data.leaf.predictor;
        return first + 1U;
    }
    const uint32_t middle = note_node(w, tree, n->data.question.below, first);
    walk_property *p = w->properties;
    while (p->property != (uint32_t)n->property) {
        p += 1;
    }
    for (uint32_t step = 0; step <= p->cut_count; ++step) {
        if (step > 0U && p->cuts[step - 1U] >= n->data.question.threshold) {
            uint64_t words[WORDS];
            memcpy(words, &p->left[step], sizeof words);
            for (uint32_t leaf = first; leaf < middle; ++leaf) {
                words[leaf / 64U] &= ~(UINT64_C(1) << leaf % 64U);
            }
            memcpy(&p->left[step], words, sizeof words);
        }
    }
    return note_node(w, tree, n->data.question.above, middle);
}

/* Lists the thresholds of all questions, those of each property from the least one up. */
static void list_cuts(tit_learned_walk *w, const tit_tree *tree) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_node *n = &tree->nodes[i];
        if (n->property == TIT_LEAF) {
            continue;
        }
        uint32_t k = 0;
        while (k < w->count && w->properties[k].property != (uint32_t)n->property) {
            k += 1U;
        }
        walk_property *p = &w->properties[k];
        if (k == w->count) {
            w->count += 1U;
            p->property = n->property;
            memset(p->left, 255, sizeof p->left);
            w->look.properties |= 1U << n->property;
        }
        const int16_t cut = (int16_t)n->data.question.threshold;
        uint32_t at = 0;
        while (at < p->cut_count && p->cuts[at] < cut) {
            at += 1U;
        }
        if (at == p->cut_count || p->cuts[at] != cut) {
            memmove(p->cuts + at + 1U, p->cuts + at, (p->cut_count - at) * sizeof *p->cuts);
            p->cuts[at] = cut;
            p->cut_count += 1U;
        }
    }
}

tit_learned_walk *tit_learned_open_walk(const tit_tree *tree, uint32_t widest, bool plain) {
    tit_learned_walk *w = tit_new_zeroed(1, sizeof *w);
    if (w == NULL) {
        return NULL;
    }
    w->plain = plain || !tit_cpu_has_avx2();
    w->stride = ((size_t)widest + AT_ONCE - 1U) / AT_ONCE * AT_ONCE;
    w->steps = tit_new(w->stride * TIT_LEARNED_PROPERTIES);
    if (w->steps == NULL || !open_look(&w->look, widest, 0U, 0U)) {
        tit_learned_close_walk(w);
        return NULL;
    }
    list_cuts(w, tree);
    (void)note_node(w, tree, 0U, 0U);
    return w;
}

void tit_learned_close_walk(tit_learned_walk *w) {
    if (w != NULL) {
        tit_drop(w->look.memory);
        tit_drop(w->steps);
    }
    tit_drop(w);
}

/* The first leaf of a set that is not empty. */
static inline __attribute__((always_inline)) uint32_t first_leaf(const leaf_set *set) {
    uint32_t word = 0;
    while (word < WORDS - 1U && (*set)[word] == 0U) {
        word += 1U;
    }
    return word * 64U + (uint32_t)__builtin_ctzll((*set)[word]);
}

static inline __attribute__((always_inline)) void walk_row(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y,
                                                           const uint16_t *marks, uint8_t *restrict leaves,
                                                           uint16_t *restrict numbers) {
    const uint32_t width = p->width;
    look_at_row(&w->look, p, y);
    for (uint32_t k = 0; k < w->count; ++k) {
        const walk_property *q = &w->properties[k];
        find_steps(w->look.values[q->property], width, q->cuts, q->cut_count, w->steps + k * w->stride);
    }
    for (uint32_t x = 0; x < width; ++x) {
        leaf_set left = ~(leaf_set){0};
        for (uint32_t k = 0; k < w->count; ++k) {
            left &= w->properties[k].left[w->steps[k * w->stride + x]];
        }
        const uint32_t leaf = first_leaf(&left);
        const walk_leaf *l = &w->leaves[leaf];
        const int32_t off = w->look.here[x] - w->look.guesses[l->predictor][x] - l->offset;
        if (leaves != NULL) {
            leaves[x] = (uint8_t)leaf;
        }
        numbers[x] = (uint16_t)(tit_pack_signed(off) | marks[leaf]);
    }
}

static void walk_row_plainly(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y, const uint16_t *marks,
                             uint8_t *leaves, uint16_t *numbers) {
    walk_row(w, p, y, marks, leaves, numbers);
}

#if TIT_X86
TIT_AVX2 static void walk_row_fast(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y, const uint16_t *marks,
                                   uint8_t *leaves, uint16_t *numbers) {
    walk_row(w, p, y, marks, leaves, numbers);
}
#else
#define walk_row_fast walk_row_plainly
#endif

void tit_learned_walk_plane(tit_learned_walk *w, const tit_learned_plane *p, const uint16_t *marks, uint8_t *leaves,
                            uint16_t *numbers) {
    static const uint16_t no_marks[WORDS * 64];
    for (uint32_t y = 0; y < p->height; ++y) {
        const size_t at = (size_t)y * p->width;
        (w->plain ? walk_row_plainly : walk_row_fast)(w, p, y, (marks != NULL) ? marks : no_marks,
                                                      (leaves != NULL) ? leaves + at : NULL, numbers + at);
    }
}
