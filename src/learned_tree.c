#include "learned_tree.h"

#include <float.h>
#include <string.h>

#include "cpu.h"
#include "logarithm.h"
#include "memory.h"

enum {
    LOOKED_AT = 2048, /* samples of a branch, at most, to find its question */
    BEST = 2, /* predictors that a question is tried with */
    TRIED_AGAIN = 2, /* properties that are tried with all of these; the others only with the best one */
    MOST_DEPTH = 60,
    LEAST_SAMPLES = 8, /* of a branch that is worth a question */
    TERMS = LOOKED_AT + 2,
    NUMBERS = 1 << 16,
    MANY = 96, /* samples, from which on counting them in a table is faster than sorting them */
    WIDTH = 8, /* of the vectors, however the processor makes them up; sums depend on it */
    STEPS = TIT_LEARNED_CUTS + 1,
};

static const float QUESTION_BITS = 30.0F; /* what a question has to save */
static const float TOKEN_BITS = 3.5F; /* what a token takes in the description of a code, */
static const float LOG_SHARE = 0.5F; /* and that for each bit of its count */

typedef struct grower {
    const tit_learned_samples *samples;
    tit_learned_tree *out;
    uint32_t *items; /* the samples, those of each branch side by side */
    bool is_fast; /* the processor has AVX2 */
    uint32_t looked_at[LOOKED_AT]; /* the samples of the branch at hand, */
    uint8_t tokens[BEST][LOOKED_AT]; /* and what the best predictors leave of them */
    uint16_t *order; /* tokens of those that are looked at, of both predictors, by the steps of a property */
    uint32_t *uses; /* of each number, for the leaf at hand */
    uint32_t branches; /* that have ended or will */
    float products[TERMS]; /* a count times its logarithm */
    float steps[TERMS]; /* what one more of a token that has come so often changes, but for the total */
    float extra[TIT_LEARNED_TOKENS]; /* raw bits */
} grower;

typedef struct question {
    float bits; /* what both sides take */
    uint32_t property;
    uint32_t cut;
} question;

/* Numbers with a code of their own, at most LOOKED_AT of them, and what they and its description take, about. */
typedef struct tally {
    uint32_t counts[TIT_LEARNED_TOKENS];
    float bits; /* without what follows from the total */
} tally;

/* Some samples that are not divided yet, of which every step-th one is looked at. */
typedef struct branch {
    uint32_t *items;
    uint32_t count;
    uint32_t step;
    uint32_t looked_at;
    uint32_t best[BEST]; /* the predictors that leave the least, the best one first */
    tally tallies[BEST]; /* of what they leave */
} branch;

static void add(const grower *g, tally *t, uint32_t token) {
    t->bits += g->steps[t->counts[token]++] + g->extra[token];
}

static void take(const grower *g, tally *t, uint32_t token) {
    t->bits -= g->steps[--t->counts[token]] + g->extra[token];
}

static const uint8_t *tokens_of(const grower *g, uint32_t predictor) {
    return g->samples->tokens + (size_t)predictor * g->samples->count;
}

/* Finds the best predictors for a branch, and returns what the best one leaves. */
static float choose_predictors(const grower *g, branch *b) {
    float bits[BEST];
    for (uint32_t i = 0; i < BEST; ++i) {
        bits[i] = FLT_MAX;
    }
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        const uint8_t *tokens = tokens_of(g, p);
        tally t = {0};
        for (uint32_t i = 0; i < b->count; i += b->step) {
            add(g, &t, tokens[b->items[i]]);
        }
        const float own = t.bits + g->products[b->looked_at];
        uint32_t at = BEST;
        while (at > 0U && own < bits[at - 1U]) {
            at -= 1U;
        }
        for (uint32_t i = BEST - 1U; i > at; --i) {
            bits[i] = bits[i - 1U];
            b->best[i] = b->best[i - 1U];
            b->tallies[i] = b->tallies[i - 1U];
        }
        if (at < BEST) {
            bits[at] = own;
            b->best[at] = p;
            b->tallies[at] = t;
        }
    }
    return bits[0];
}

/* Sorts the tokens of the samples that are looked at by the steps of a property, and notes where each step ends. */
static uint32_t sort_by_step(const grower *g, uint32_t property, const branch *b, uint32_t ends[TIT_LEARNED_CUTS + 1]) {
    const uint8_t *steps = g->samples->steps + (size_t)property * g->samples->count;
    const uint8_t *first = tokens_of(g, b->best[0]);
    const uint8_t *second = tokens_of(g, b->best[1]);
    uint32_t starts[TIT_LEARNED_CUTS + 1] = {0};
    for (uint32_t i = 0; i < b->count; i += b->step) {
        starts[steps[b->items[i]]] += 1U;
    }
    uint32_t sum = 0;
    uint32_t used = 0;
    for (uint32_t k = 0; k <= g->samples->cut_counts[property]; ++k) {
        used += (starts[k] > 0U) ? 1U : 0U;
        const uint32_t start = sum;
        sum += starts[k];
        starts[k] = start;
        ends[k] = sum;
    }
    for (uint32_t i = 0; used > 1U && i < b->count; i += b->step) {
        const uint32_t item = b->items[i];
        g->order[starts[steps[item]]++] = (uint16_t)(first[item] | second[item] << 8U);
    }
    return used;
}

/* What the samples below each cut of a property take, and those above it, with the better predictor for each. */
typedef struct sides {
    float below[TIT_LEARNED_CUTS];
    float above[TIT_LEARNED_CUTS];
} sides;

/* Prices all cuts of a property, whose samples are in order, with one of the predictors. */
static void price_cuts(const grower *g, uint32_t cuts, const uint32_t *ends, uint32_t number, const tally *whole,
                       sides *s) {
    tally left = {0};
    tally right = *whole;
    uint32_t at = 0;
    for (uint32_t k = 0; k < cuts; ++k) {
        for (; at < ends[k]; ++at) {
            const uint32_t token = (uint32_t)g->order[at] >> (8U * number) & 0xFFU;
            add(g, &left, token);
            take(g, &right, token);
        }
        const float less = left.bits + g->products[at];
        const float more = right.bits + g->products[ends[cuts] - at];
        s->below[k] = (less < s->below[k]) ? less : s->below[k];
        s->above[k] = (more < s->above[k]) ? more : s->above[k];
    }
}

typedef uint16_t table[STEPS][TIT_LEARNED_TOKENS]; /* how often each token comes on each step of a property */
typedef uint32_t counts_lanes __attribute__((vector_size(WIDTH * sizeof(uint32_t))));
typedef int32_t int_lanes __attribute__((vector_size(WIDTH * sizeof(int32_t))));
typedef uint16_t short_lanes __attribute__((vector_size(WIDTH * sizeof(uint16_t))));
typedef float float_lanes __attribute__((vector_size(WIDTH * sizeof(float))));

/* Adds what some tokens take to a sum, but for what follows from the total. */
static inline __attribute__((always_inline)) void add_cost(float_lanes *sum, const counts_lanes *c,
                                                           const float_lanes *extra) {
    const float_lanes count = __builtin_convertvector((int_lanes)*c, float_lanes);
    const int_lanes image = (int_lanes)count;
    const float_lanes whole = __builtin_convertvector((image >> 23) - 127, float_lanes);
    const float_lanes x = (float_lanes)((image & 0x7FFFFF) | 0x3F800000) - 1.0F;
    const float_lanes log = whole + x * (1.438073F + x * (-0.674767F + x * (0.317001F + x * -0.080307F)));
    const float_lanes bits = count * (*extra - log) + TOKEN_BITS + LOG_SHARE * log;
    *sum += (float_lanes)((int_lanes)bits & ((int_lanes)*c > 0));
}

static inline float add_lanes(const float_lanes *v) {
    float l[WIDTH];
    memcpy(l, v, sizeof l);
    return ((l[0] + l[4]) + (l[1] + l[5])) + ((l[2] + l[6]) + (l[3] + l[7]));
}

/* Prices all cuts of a property by its table. Only the tokens of the first groups come up. */
static inline __attribute__((always_inline)) void price_table(const grower *g, table t, uint32_t cuts,
                                                              const uint32_t *ends, const tally *whole, uint32_t groups,
                                                              sides *s) {
    counts_lanes below[TIT_LEARNED_TOKENS / WIDTH] = {{0}};
    counts_lanes all[TIT_LEARNED_TOKENS / WIDTH];
    float_lanes extra[TIT_LEARNED_TOKENS / WIDTH];
    memcpy(all, whole->counts, sizeof all);
    memcpy(extra, g->extra, sizeof extra);
    for (uint32_t k = 0, last = 0; k < cuts; ++k) {
        if (ends[k] == last) {
            continue;
        }
        last = ends[k];
        float_lanes less = {0};
        float_lanes more = {0};
        for (uint32_t i = 0; i < groups; ++i) {
            short_lanes here;
            memcpy(&here, t[k] + (size_t)i * WIDTH, sizeof here);
            below[i] += __builtin_convertvector(here, counts_lanes);
            const counts_lanes above = all[i] - below[i];
            add_cost(&less, &below[i], &extra[i]);
            add_cost(&more, &above, &extra[i]);
        }
        const float left = add_lanes(&less) + g->products[last];
        const float right = add_lanes(&more) + g->products[ends[cuts] - last];
        s->below[k] = (left < s->below[k]) ? left : s->below[k];
        s->above[k] = (right < s->above[k]) ? right : s->above[k];
    }
}

static void price_table_plainly(const grower *g, table t, uint32_t cuts, const uint32_t *ends, const tally *whole,
                                uint32_t groups, sides *s) {
    price_table(g, t, cuts, ends, whole, groups, s);
}

#if TIT_X86
TIT_AVX2 static void price_table_fast(const grower *g, table t, uint32_t cuts, const uint32_t *ends, const tally *whole,
                                      uint32_t groups, sides *s) {
    price_table(g, t, cuts, ends, whole, groups, s);
}
#else
#define price_table_fast price_table_plainly
#endif

/* Vectors that hold all tokens that come up. */
static uint32_t count_groups(const tally *t) {
    uint32_t last = TIT_LEARNED_TOKENS - 1U;
    while (last > 0U && t->counts[last] == 0U) {
        last -= 1U;
    }
    return last / WIDTH + 1U;
}

/* Notes the samples that are looked at of a branch with many. */
static void list_samples(grower *g, const branch *b) {
    const uint8_t *first = tokens_of(g, b->best[0]);
    const uint8_t *second = tokens_of(g, b->best[1]);
    for (uint32_t i = 0; i < b->looked_at; ++i) {
        const uint32_t item = b->items[(size_t)i * b->step];
        g->looked_at[i] = item;
        g->tokens[0][i] = first[item];
        g->tokens[1][i] = second[item];
    }
}

/* Prices all cuts of a property for a branch whose samples are listed. False when all are on one step. */
static bool count_cuts(const grower *g, uint32_t property, const branch *b, uint32_t predictors, uint32_t *ends,
                       sides *s) {
    const uint8_t *steps = g->samples->steps + (size_t)property * g->samples->count;
    const uint32_t cuts = g->samples->cut_counts[property];
    for (uint32_t i = 0; i < predictors; ++i) {
        const uint32_t groups = count_groups(&b->tallies[i]);
        table t;
        memset(t, 0, (cuts + 1U) * sizeof t[0]);
        for (uint32_t k = 0; k < b->looked_at; ++k) {
            t[steps[g->looked_at[k]]][g->tokens[i][k]] += 1U;
        }
        uint32_t sum = 0;
        uint32_t used = 0;
        for (uint32_t k = 0; k <= cuts; ++k) {
            const uint32_t before = sum;
            for (uint32_t token = 0; token < groups * WIDTH; ++token) {
                sum += t[k][token];
            }
            used += (sum > before) ? 1U : 0U;
            ends[k] = sum;
        }
        if (used < 2U) {
            return false;
        }
        if (g->is_fast) {
            price_table_fast(g, t, cuts, ends, &b->tallies[i], groups, s);
        } else {
            price_table_plainly(g, t, cuts, ends, &b->tallies[i], groups, s);
        }
    }
    return true;
}

/* The same for a branch of few samples. */
static bool sort_cuts(const grower *g, uint32_t property, const branch *b, uint32_t predictors, uint32_t *ends,
                      sides *s) {
    if (sort_by_step(g, property, b, ends) < 2U) {
        return false;
    }
    for (uint32_t i = 0; i < predictors; ++i) {
        price_cuts(g, g->samples->cut_counts[property], ends, i, &b->tallies[i], s);
    }
    return true;
}

/* Finds the best cut of a property with the first predictors of the best ones. */
static question try_property(const grower *g, uint32_t property, const branch *b, uint32_t predictors) {
    question q = {.bits = FLT_MAX, .property = property};
    uint32_t ends[STEPS];
    const uint32_t cuts = g->samples->cut_counts[property];
    sides s;
    for (uint32_t k = 0; k < cuts; ++k) {
        s.below[k] = FLT_MAX;
        s.above[k] = FLT_MAX;
    }
    if (cuts == 0U || !((b->looked_at >= MANY) ? count_cuts(g, property, b, predictors, ends, &s)
                                               : sort_cuts(g, property, b, predictors, ends, &s))) {
        return q;
    }
    for (uint32_t k = 0; k < cuts; ++k) {
        const float bits = s.below[k] + s.above[k];
        if (ends[k] > 1U && ends[cuts] - ends[k] > 1U && bits < q.bits) {
            q.bits = bits;
            q.cut = k;
        }
    }
    return q;
}

/* Looks for the question that saves most: at all properties with one predictor, and at the best of them with more. */
static question find_question(grower *g, const branch *b) {
    question tried[TIT_LEARNED_PROPERTIES];
    question best = {.bits = FLT_MAX};
    if (b->looked_at >= MANY) {
        list_samples(g, b);
    }
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        tried[p] = try_property(g, p, b, 1U);
    }
    for (uint32_t i = 0; i < TRIED_AGAIN; ++i) {
        question *first = &tried[0];
        for (uint32_t p = 1; p < TIT_LEARNED_PROPERTIES; ++p) {
            first = (tried[p].bits < first->bits) ? &tried[p] : first;
        }
        if (first->bits == FLT_MAX) {
            break;
        }
        const question q = try_property(g, first->property, b, BEST);
        best = (q.bits < best.bits) ? q : best;
        first->bits = FLT_MAX;
    }
    return best;
}

/* The number that comes most often in a leaf with a predictor. */
static uint32_t most_common(const grower *g, const uint16_t *numbers, const uint32_t *items, uint32_t count) {
    uint32_t best = 0;
    uint32_t most = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = numbers[items[i]];
        const uint32_t uses = ++g->uses[number];
        if (uses > most || (uses == most && number < best)) {
            most = uses;
            best = number;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        g->uses[numbers[items[i]]] = 0;
    }
    return best;
}

static int32_t unfold(uint32_t number) {
    return (int32_t)(number >> 1U) ^ -(int32_t)(number & 1U);
}

/* What the numbers of a leaf take when an offset is taken off each. Counts may be large here. */
static float offset_bits(const uint16_t *numbers, const uint32_t *items, uint32_t count, int32_t offset) {
    uint32_t counts[TIT_LEARNED_TOKENS] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = tit_pack_signed(unfold(numbers[items[i]]) - offset);
        counts[tit_tokenize(tit_learned_config, number).token] += 1U;
    }
    float bits = (float)count * tit_log2(count);
    for (uint32_t t = 0; t < TIT_LEARNED_TOKENS; ++t) {
        if (counts[t] > 0U) {
            const float log = tit_log2(counts[t]);
            bits += (float)counts[t] * ((float)tit_learned_extra_bits(t) - log) + TOKEN_BITS + LOG_SHARE * log;
        }
    }
    return bits;
}

/* Ends a branch. The number that comes most often is taken off all, so that leaves of different numbers are alike. */
static uint32_t add_leaf(grower *g, const uint32_t *items, uint32_t count, const uint32_t best[BEST]) {
    const tit_learned_samples *s = g->samples;
    float least = FLT_MAX;
    uint32_t predictor = 0;
    int32_t offset = 0;
    for (uint32_t k = 0; k <= BEST; ++k) {
        const uint32_t p = (k < BEST) ? best[k] : (uint32_t)TIT_PREDICT_ZERO; /* which offsets help most */
        const uint16_t *numbers = s->numbers + (size_t)p * s->count;
        const int32_t offsets[2] = {0, unfold(most_common(g, numbers, items, count))};
        for (uint32_t i = 0; i < ((offsets[1] != 0) ? 2U : 1U); ++i) {
            const float own = (i == 0U) ? 0.0F : 4.0F + 2.0F * tit_log2(tit_pack_signed(offsets[1]));
            const float bits = own + offset_bits(numbers, items, count, offsets[i]);
            if (bits < least) {
                least = bits;
                predictor = p;
                offset = offsets[i];
            }
        }
    }
    const uint16_t *numbers = s->numbers + (size_t)predictor * s->count;
    const uint8_t leaf = (uint8_t)g->out->leaves++;
    for (uint32_t i = 0; i < count; ++i) {
        g->out->contexts[items[i]] = leaf;
        g->out->numbers[items[i]] = (uint16_t)tit_pack_signed(unfold(numbers[items[i]]) - offset);
    }
    g->out->bits += least;
    return tit_add_leaf(&g->out->tree, (tit_predictor)predictor, offset, leaf);
}

/* Puts the samples below a cut in front of the others, and returns how many there are. */
static uint32_t divide(const uint8_t *steps, uint32_t cut, uint32_t *items, uint32_t count) {
    uint32_t low = 0;
    uint32_t high = count;
    while (low < high) {
        const uint32_t item = items[low];
        if (steps[item] <= cut) {
            low += 1U;
        } else {
            high -= 1U;
            items[low] = items[high];
            items[high] = item;
        }
    }
    return low;
}

/* Grows the tree for at least one sample, and returns its root. */
static uint32_t grow(grower *g, uint32_t *items, uint32_t count, uint32_t depth) {
    branch b = {.items = items, .count = count, .step = (count + LOOKED_AT - 1U) / LOOKED_AT};
    b.looked_at = (count + b.step - 1U) / b.step;
    const float limit = choose_predictors(g, &b) - QUESTION_BITS / (float)b.step;
    question q = {.bits = FLT_MAX};
    if (g->branches < TIT_LEARNED_LEAVES && depth < MOST_DEPTH && count >= LEAST_SAMPLES && limit > 0.0F) {
        q = find_question(g, &b);
    }
    if (q.bits >= limit) {
        return add_leaf(g, items, count, b.best);
    }
    g->branches += 1U;
    const uint32_t node =
        tit_add_question(&g->out->tree, (tit_property)q.property, g->samples->cuts[q.property][q.cut]);
    const uint8_t *steps = g->samples->steps + (size_t)q.property * g->samples->count;
    const uint32_t below = divide(steps, q.cut, items, count);
    const uint32_t less = grow(g, items, below, depth + 1U);
    const uint32_t more = grow(g, items + below, count - below, depth + 1U);
    g->out->tree.nodes[node].data.question.below = (uint16_t)less;
    g->out->tree.nodes[node].data.question.above = (uint16_t)more;
    return node;
}

static void prepare_prices(grower *g) {
    float before = 0.0F; /* what a token takes that has come once less */
    g->products[0] = 0.0F;
    for (uint32_t i = 1; i < TERMS; ++i) {
        const float log = tit_log2(i);
        g->products[i] = (float)i * log;
        const float bits = TOKEN_BITS + LOG_SHARE * log - g->products[i];
        g->steps[i - 1U] = bits - before;
        before = bits;
    }
    g->steps[TERMS - 1] = 0.0F;
    for (uint32_t t = 0; t < TIT_LEARNED_TOKENS; ++t) {
        g->extra[t] = (float)tit_learned_extra_bits(t);
    }
}

tit_learned_tree *tit_learned_grow(const tit_learned_samples *samples) {
    const size_t count = samples->count;
    grower *g = tit_new_zeroed(1, sizeof *g);
    tit_learned_tree *out = tit_new_zeroed(1, sizeof *out);
    bool ok = g != NULL && out != NULL;
    if (ok) {
        g->samples = samples;
        g->out = out;
        g->branches = 1;
        g->is_fast = tit_cpu_has_avx2();
        g->items = tit_new(count * sizeof *g->items);
        g->order = tit_new((LOOKED_AT + 1U) * sizeof *g->order);
        g->uses = tit_new_zeroed(NUMBERS, sizeof *g->uses);
        out->contexts = tit_new(count);
        out->numbers = tit_new(count * sizeof *out->numbers);
        ok = g->items != NULL && g->order != NULL && g->uses != NULL && out->contexts != NULL && out->numbers != NULL;
    }
    if (ok) {
        prepare_prices(g);
        for (uint32_t i = 0; i < samples->count; ++i) {
            g->items[i] = i;
        }
        (void)grow(g, g->items, samples->count, 0U);
    }
    if (g != NULL) {
        tit_drop(g->items);
        tit_drop(g->order);
        tit_drop(g->uses);
    }
    tit_drop(g);
    if (!ok) {
        tit_learned_tree_close(out);
        return NULL;
    }
    return out;
}

void tit_learned_tree_close(tit_learned_tree *tree) {
    if (tree != NULL) {
        tit_drop(tree->contexts);
        tit_drop(tree->numbers);
    }
    tit_drop(tree);
}
