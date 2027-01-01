#include "learned_walk.h"

#include <assert.h>

#include "cpu.h"
#include "learned_look.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

/*
 * Each value of a property leaves over only some of the leaves: those that no question about it turns away. The leaf of
 * a sample is the only one that all of its properties leave over, so no question is ever asked. As most values lie
 * between the same two cuts, the sets of leaves are kept once for each step between cuts.
 */
enum {
    AT_ONCE = TIT_LOOK_PADDING,
    MOST_QUESTIONS = TIT_WALK_LEAVES - 1,
    MOST_STEPS = MOST_QUESTIONS + TIT_LEARNED_PROPERTIES,
    WORD_BITS = 64,
    SET_WORDS = TIT_WALK_LEAVES / WORD_BITS,
    TOGETHER = 4, /* properties */
};

typedef uint64_t leaf_set __attribute__((vector_size(SET_WORDS * sizeof(uint64_t)), aligned(sizeof(uint64_t))));

typedef struct question {
    uint16_t property;
    int16_t cut;
    uint16_t first; /* of the leaves below */
    uint16_t middle; /* the first one above */
    uint16_t end;
} question;

/* A property that is asked about. */
typedef struct aspect {
    int16_t *values; /* in the look */
    int16_t least; /* values up to this one lie below all cuts, */
    int16_t most; /* and from this one on above all */
    uint16_t first_step;
    uint16_t steps;
    uint16_t *places; /* for the values between, where the sets begin that they leave over, in bytes */
} aspect;

struct tit_learned_walk {
    leaf_set steps[MOST_STEPS];
    question questions[MOST_QUESTIONS];
    uint32_t question_count;
    aspect aspects[TIT_LEARNED_PROPERTIES];
    uint32_t aspect_count;
    uint16_t predictors[TIT_WALK_LEAVES];
    int16_t offsets[TIT_WALK_LEAVES];
    uint32_t leaf_count;
    bool has_offsets;
    tit_learned_look look;
    bool plain;
};

/* Notes what is under a node. */
static void note_node(tit_learned_walk *w, const tit_tree *tree, uint32_t node) {
    const tit_node *n = &tree->nodes[node];
    if (n->property == TIT_LEAF) {
        assert(w->leaf_count < TIT_WALK_LEAVES);
        w->look.predictors |= 1U << n->data.leaf.predictor;
        w->predictors[w->leaf_count] = (uint16_t)n->data.leaf.predictor;
        w->offsets[w->leaf_count++] = (int16_t)n->data.leaf.offset;
        w->has_offsets = w->has_offsets || n->data.leaf.offset != 0;
        return;
    }
    question q = {
        .property = (uint16_t)n->property,
        .cut = (int16_t)n->data.question.threshold,
        .first = (uint16_t)w->leaf_count,
    };
    note_node(w, tree, n->data.question.below);
    q.middle = (uint16_t)w->leaf_count;
    note_node(w, tree, n->data.question.above);
    q.end = (uint16_t)w->leaf_count;
    w->look.properties |= 1U << n->property;
    w->questions[w->question_count++] = q;
}

static void take_out(leaf_set *set, uint32_t first, uint32_t end) {
    for (uint32_t i = first; i < end; ++i) {
        (*set)[i / WORD_BITS] &= ~(1ULL << (i % WORD_BITS));
    }
}

/* Finds the steps of a property, and what each leaves over. */
static bool note_property(tit_learned_walk *w, uint32_t property, uint32_t *steps) {
    int32_t least = INT16_MAX;
    int32_t most = INT16_MIN;
    for (uint32_t i = 0; i < w->question_count; ++i) {
        const question *q = &w->questions[i];
        least = (q->property == property && q->cut < least) ? q->cut : least;
        most = (q->property == property && q->cut > most) ? q->cut : most;
    }
    most = (most < INT16_MAX) ? most + 1 : most;
    aspect *a = &w->aspects[w->aspect_count++];
    *a = (aspect){.values = w->look.values[property], .least = (int16_t)least, .most = (int16_t)most};
    const uint32_t span = (uint32_t)(most - least) + 1U;
    a->places = tit_new_zeroed(span + 1U, sizeof *a->places);
    if (a->places == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < w->question_count; ++i) {
        const question *q = &w->questions[i];
        if (q->property == property) {
            a->places[q->cut - least + 1] = 1U;
        }
    }
    uint32_t step = *steps;
    for (uint32_t i = 0; i < span; ++i) {
        step += a->places[i];
        a->places[i] = (uint16_t)(step * sizeof(leaf_set));
    }
    for (uint32_t k = *steps; k <= step; ++k) {
        memset(&w->steps[k], 255, sizeof w->steps[k]);
        take_out(&w->steps[k], w->leaf_count, TIT_WALK_LEAVES);
    }
    for (uint32_t i = 0; i < w->question_count; ++i) {
        const question *q = &w->questions[i];
        for (uint32_t k = *steps; q->property == property && k <= step; ++k) {
            const bool above = k * sizeof(leaf_set) > a->places[q->cut - least];
            take_out(&w->steps[k], above ? q->first : q->middle, above ? q->middle : q->end);
        }
    }
    *steps = step + 1U;
    return true;
}

tit_learned_walk *tit_learned_open_walk(const tit_tree *tree, uint32_t root, uint32_t widest, bool plain) {
    tit_learned_walk *w = tit_new_zeroed(1, sizeof *w);
    if (w == NULL) {
        return NULL;
    }
    note_node(w, tree, root);
    w->plain = plain || !tit_cpu_has_vectors();
    bool ok = tit_open_look(&w->look, widest, w->look.properties, w->look.predictors);
    uint32_t steps = 0;
    for (uint32_t i = 0; ok && i < TIT_LEARNED_PROPERTIES; ++i) {
        ok = (w->look.properties >> i & 1U) == 0U || note_property(w, i, &steps);
    }
    if (!ok) {
        tit_learned_close_walk(w);
        return NULL;
    }
    return w;
}

void tit_learned_close_walk(tit_learned_walk *w) {
    for (uint32_t i = 0; w != NULL && i < w->aspect_count; ++i) {
        tit_drop(w->aspects[i].places);
    }
    if (w != NULL) {
        tit_drop(w->look.memory);
    }
    tit_drop(w);
}

/* Makes places in the tables out of the values of a row. */
static inline __attribute__((always_inline)) void index_values(const aspect *a, uint32_t width) {
    int16_t *restrict values = a->values;
    const int16_t least = a->least;
    const int16_t most = a->most;
    for (uint32_t x = 0; x < width; ++x) {
        const int16_t raised = (values[x] > least) ? values[x] : least;
        values[x] = (int16_t)(((raised < most) ? raised : most) - least);
    }
}

/* Leaves over in each set only what some properties do. */
static inline __attribute__((always_inline)) void narrow(const tit_learned_walk *w, uint32_t first, uint32_t x,
                                                         leaf_set sets[AT_ONCE]) {
    const uint32_t last = w->aspect_count - 1U;
    const uint16_t *values[TOGETHER];
    const uint16_t *places[TOGETHER];
    for (uint32_t i = 0; i < TOGETHER; ++i) { /* to ask for the last one again changes nothing */
        const aspect *a = &w->aspects[(first + i < last) ? first + i : last];
        values[i] = (const uint16_t *)a->values + x;
        places[i] = a->places;
    }
    const uint8_t *steps = (const uint8_t *)w->steps;
    for (uint32_t k = 0; k < AT_ONCE; ++k) {
        leaf_set set = *(const leaf_set *)(steps + places[0][values[0][k]]);
        set &= *(const leaf_set *)(steps + places[1][values[1][k]]);
        set &= *(const leaf_set *)(steps + places[2][values[2][k]]);
        set &= *(const leaf_set *)(steps + places[3][values[3][k]]);
        sets[k] = (first > 0U) ? sets[k] & set : set;
    }
}

typedef uint8_t finding[AT_ONCE];

/* Names the only leaf in each set. */
static void name_leaves_plainly(const leaf_set sets[AT_ONCE], finding found) {
    for (uint32_t k = 0; k < AT_ONCE; ++k) {
        const uint64_t odd = sets[k][1] | sets[k][3];
        const uint32_t word = ((odd != 0U) ? 1U : 0U) + (((sets[k][2] | sets[k][3]) != 0U) ? 2U : 0U);
        found[k] = (uint8_t)(word * WORD_BITS + (uint32_t)__builtin_ctzll(sets[k][0] | sets[k][2] | odd));
    }
}

#if TIT_VECTORS
TIT_AVX2 static void name_leaves_fast(const leaf_set sets[AT_ONCE], finding found) {
    static const uint8_t words[] = {0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 2, 0, 1, 0}; /* by which of the four are empty */
    for (uint32_t k = 0; k < AT_ONCE; ++k) {
        const __m256i empty = _mm256_cmpeq_epi64(_mm256_loadu_si256((const __m256i *)&sets[k]), _mm256_setzero_si256());
        const uint32_t word = words[_mm256_movemask_pd(_mm256_castsi256_pd(empty))];
        found[k] = (uint8_t)(word * WORD_BITS + (uint32_t)__builtin_ctzll(sets[k][word]));
    }
}
#else
#define name_leaves_fast name_leaves_plainly
#endif

/* Finds the leaves of the samples from x on. */
static inline __attribute__((always_inline)) void find_leaves(const tit_learned_walk *w, uint32_t x, finding found,
                                                              bool fast) {
    leaf_set sets[AT_ONCE];
    if (w->aspect_count == 0U) {
        memset(found, 0, sizeof(finding));
        return;
    }
    narrow(w, 0U, x, sets);
    for (uint32_t i = TOGETHER; i < w->aspect_count; i += TOGETHER) {
        narrow(w, i, x, sets);
    }
    (fast ? name_leaves_fast : name_leaves_plainly)(sets, found);
}

/* What is written of the samples from x on. */
static inline __attribute__((always_inline)) void find_numbers(const tit_learned_walk *w, uint32_t x,
                                                               const finding found, uint16_t numbers[AT_ONCE]) {
    uint16_t predictors[AT_ONCE];
    uint16_t guess[AT_ONCE] = {0};
    for (uint32_t k = 0; k < AT_ONCE; ++k) {
        predictors[k] = w->predictors[found[k]];
    }
    for (uint32_t p = 1; p < TIT_LEARNED_PREDICTORS; ++p) { /* the first one guesses 0 */
        if ((w->look.predictors >> p & 1U) == 0U) {
            continue;
        }
        const int16_t *guesses = w->look.guesses[p] + x;
        for (uint32_t k = 0; k < AT_ONCE; ++k) {
            const uint16_t is_taken = (uint16_t)((predictors[k] == p) ? UINT16_MAX : 0U);
            guess[k] = (uint16_t)(guess[k] | ((uint16_t)guesses[k] & is_taken));
        }
    }
    if (w->has_offsets) {
        for (uint32_t k = 0; k < AT_ONCE; ++k) {
            guess[k] = (uint16_t)(guess[k] + (uint16_t)w->offsets[found[k]]);
        }
    }
    const int16_t *here = w->look.here + x;
    for (uint32_t k = 0; k < AT_ONCE; ++k) {
        const int16_t off = (int16_t)((uint16_t)here[k] - guess[k]);
        numbers[k] = (uint16_t)((uint16_t)(off * 2) ^ (uint16_t)(off >> 15));
    }
}

static inline __attribute__((always_inline)) void walk_row(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y,
                                                           uint8_t *restrict leaves, uint16_t *restrict numbers,
                                                           bool fast) {
    tit_look_at_row(&w->look, p, y);
    for (uint32_t i = 0; i < w->aspect_count; ++i) {
        index_values(&w->aspects[i], p->width);
    }
    for (uint32_t x = 0; x < p->width; x += AT_ONCE) {
        const uint32_t count = (p->width - x < AT_ONCE) ? p->width - x : AT_ONCE;
        finding found;
        uint16_t found_numbers[AT_ONCE];
        find_leaves(w, x, found, fast);
        find_numbers(w, x, found, found_numbers);
        memcpy(leaves + x, found, count);
        memcpy(numbers + x, found_numbers, count * sizeof *numbers);
    }
}

static void walk_row_plainly(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y, uint8_t *leaves,
                             uint16_t *numbers) {
    walk_row(w, p, y, leaves, numbers, false);
}

#if TIT_VECTORS
TIT_AVX2 static void walk_row_fast(tit_learned_walk *w, const tit_learned_plane *p, uint32_t y, uint8_t *leaves,
                                   uint16_t *numbers) {
    walk_row(w, p, y, leaves, numbers, true);
}
#else
#define walk_row_fast walk_row_plainly
#endif

void tit_learned_walk_plane(tit_learned_walk *w, const tit_learned_plane *p, uint8_t *leaves, uint16_t *numbers) {
    for (uint32_t y = 0; y < p->height; ++y) {
        const size_t at = (size_t)y * p->width;
        (w->plain ? walk_row_plainly : walk_row_fast)(w, p, y, leaves + at, numbers + at);
    }
}
