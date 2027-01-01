#include "learned_tree.h"

#include <float.h>
#include <stdatomic.h>
#include <string.h>

#include "cpu.h"
#include "logarithm.h"
#include "memory.h"

enum {
    BEST = 2, /* predictors that a question is tried with */
    TRIED_AGAIN = 2, /* properties that are tried with all of these; the others only with the best one */
    LOOKED_AT_AGAIN = 2048, /* samples of a branch, at most, for that */
    MOST_DEPTH = 60,
    LEAST_SAMPLES = 8, /* of a branch that is worth a question */
    WIDTH = 8, /* of the vectors, however the processor makes them up; sums depend on it */
    HALVES = TIT_LEARNED_CLASSES / WIDTH,
    STEPS = TIT_LEARNED_CUTS + 1,
    CLASSES = TIT_LEARNED_CLASSES,
    TOKENS = 48,
    NEVER_ASKED = TIT_LEARNED_LEAVES,
    BEYOND_ALL = TIT_LEARNED_LARGEST - 1, /* no sample is above it */
};

static const float QUESTION_BITS = 30.0F; /* what a question has to save */
static const float LEAST_SAVED = 7.0F; /* and what of that in the samples alone, where these are a part */
static const float STAYS = 1.05F; /* times the least bits: what the predictor in the tables may leave */
static const float TOKEN_BITS = 3.5F; /* what a token takes in the description of a code, */
static const float LOG_SHARE = 0.5F; /* and that for each bit of its count */

/* Raw bits of the numbers of a class, about. */
static const float class_bits[CLASSES] = {0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F, 2.0F, 2.0F,
                                          3.0F, 3.0F, 4.0F, 4.0F, 6.0F, 7.0F, 9.5F, 12.0F};

/* Prices numbers. 65,535 is the largest one. */
static const tit_uint_config exact = {.split = 4, .msb = 1, .lsb = 0};

typedef uint16_t table[STEPS][CLASSES]; /* how often each class comes on each step of a property */

typedef struct question {
    float bits; /* what both sides take */
    uint32_t property;
    uint32_t cut;
} question;

/* Some samples that are not divided yet. */
typedef struct branch {
    uint32_t first; /* of its records, which stand side by side */
    uint32_t count;
    uint32_t depth;
    uint32_t node; /* that stands for it */
    uint32_t classes[TIT_LEARNED_PREDICTORS][CLASSES]; /* of what each predictor leaves */
    uint32_t best[BEST]; /* the predictors that leave the least, the best one first */
    uint32_t counted; /* the one in the tables */
    float bits; /* that the best one leaves */
    question question; /* the one that saves most, */
    float gain; /* so many bits of the samples, or 0 */
    table *tables; /* those of all properties for that predictor, or null where there is nothing to ask */
} branch;

/* Some samples, and the question that divides them, if any. */
typedef struct grown_node {
    uint32_t first; /* of the records, which stand side by side */
    uint32_t count;
    uint32_t best[BEST]; /* predictors */
    uint32_t turn; /* questions that were asked before this one, or NEVER_ASKED */
    uint32_t property;
    uint32_t cut;
    uint32_t below; /* nodes */
    uint32_t above;
    bool is_left; /* when it is known how many questions are asked */
    uint32_t predictor; /* what it says as a leaf, */
    int32_t offset;
    float bits; /* and what its samples take then */
} grown_node;

typedef struct grower {
    tit_learned_samples *samples;
    uint32_t properties[TIT_LEARNED_PROPERTIES]; /* that have cuts */
    uint32_t property_count;
    float need; /* bits that a question has to save */
    branch branches[TIT_LEARNED_LEAVES];
    uint32_t count; /* of them */
    uint32_t most; /* of them */
    float gains[TIT_LEARNED_LEAVES]; /* of the questions for all samples, in the order that they were asked in */
    uint32_t taken; /* of these, for the tree in the end */
    grown_node nodes[2 * TIT_LEARNED_LEAVES];
    uint32_t node_count;
    table *others; /* tables for another predictor, if they were needed yet, */
    table spare; /* and that of one property */
    bool failed; /* to get memory */
    bool is_fast; /* the processor has AVX2 */
} grower;

typedef uint32_t counts_lanes __attribute__((vector_size(WIDTH * sizeof(uint32_t))));
typedef int32_t int_lanes __attribute__((vector_size(WIDTH * sizeof(int32_t))));
typedef uint16_t short_lanes __attribute__((vector_size(WIDTH * sizeof(uint16_t))));
typedef float float_lanes __attribute__((vector_size(WIDTH * sizeof(float))));

/* Adds what some classes take to a sum, but for what follows from the total. */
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

static inline __attribute__((always_inline)) float add_lanes(const float_lanes *v) {
    float l[WIDTH];
    memcpy(l, v, sizeof l);
    return ((l[0] + l[4]) + (l[1] + l[5])) + ((l[2] + l[6]) + (l[3] + l[7]));
}

static float total_bits(uint32_t count) {
    return (count > 0U) ? (float)count * tit_log2(count) : 0.0F;
}

static float cost_of(const uint32_t classes[CLASSES], uint32_t count) {
    float_lanes sum = {0};
    for (uint32_t i = 0; i < HALVES; ++i) {
        counts_lanes counts;
        float_lanes extra;
        memcpy(&counts, classes + (size_t)i * WIDTH, sizeof counts);
        memcpy(&extra, class_bits + (size_t)i * WIDTH, sizeof extra);
        add_cost(&sum, &counts, &extra);
    }
    return add_lanes(&sum) + total_bits(count);
}

/* What the samples up to each cut of a property take, and those above it, with the better predictor for each. */
typedef struct sides {
    float below[TIT_LEARNED_CUTS];
    float above[TIT_LEARNED_CUTS];
    uint32_t ends[TIT_LEARNED_CUTS]; /* how many samples are below */
} sides;

static inline __attribute__((always_inline)) void price_table(table t, uint32_t cuts, const uint32_t *classes,
                                                              uint32_t count, sides *s) {
    counts_lanes below[HALVES] = {{0}};
    counts_lanes all[HALVES];
    float_lanes extra[HALVES];
    memcpy(all, classes, sizeof all);
    memcpy(extra, class_bits, sizeof extra);
    uint32_t sum = 0;
    for (uint32_t k = 0; k < cuts; ++k) {
        uint32_t here = 0;
        for (uint32_t i = 0; i < CLASSES; ++i) {
            here += t[k][i];
        }
        sum += here;
        s->ends[k] = sum;
        if (here == 0U) {
            continue;
        }
        float_lanes less = {0};
        float_lanes more = {0};
        for (uint32_t i = 0; i < HALVES; ++i) {
            short_lanes own;
            memcpy(&own, t[k] + (size_t)i * WIDTH, sizeof own);
            below[i] += __builtin_convertvector(own, counts_lanes);
            const counts_lanes above = all[i] - below[i];
            add_cost(&less, &below[i], &extra[i]);
            add_cost(&more, &above, &extra[i]);
        }
        const float left = add_lanes(&less) + total_bits(sum);
        const float right = add_lanes(&more) + total_bits(count - sum);
        s->below[k] = (left < s->below[k]) ? left : s->below[k];
        s->above[k] = (right < s->above[k]) ? right : s->above[k];
    }
}

static void price_table_plainly(table t, uint32_t cuts, const uint32_t *classes, uint32_t count, sides *s) {
    price_table(t, cuts, classes, count, s);
}

#if TIT_X86
TIT_AVX2 static void price_table_fast(table t, uint32_t cuts, const uint32_t *classes, uint32_t count, sides *s) {
    price_table(t, cuts, classes, count, s);
}
#else
#define price_table_fast price_table_plainly
#endif

/* The best cut of a property when all sides are priced. */
static question best_cut(const sides *s, uint32_t property, uint32_t cuts, uint32_t count) {
    question q = {.bits = FLT_MAX, .property = property};
    for (uint32_t k = 0; k < cuts; ++k) {
        const float bits = s->below[k] + s->above[k];
        if (bits < q.bits && s->ends[k] > 1U && count - s->ends[k] > 1U) {
            q.bits = bits;
            q.cut = k;
        }
    }
    return q;
}

static table *new_tables(grower *g) {
    table *tables = tit_new(g->property_count * sizeof *tables);
    g->failed = g->failed || tables == NULL;
    return tables;
}

/* Lets others have the tables of a branch that stays as it is. */
static void drop_tables(branch *b) {
    tit_drop(b->tables);
    b->tables = NULL;
}

/* Counts the classes of a branch by the steps of all properties. */
static void fill_tables(const grower *g, const branch *b, uint32_t predictor, table *to) {
    const uint32_t properties = g->property_count;
    uint8_t places[TIT_LEARNED_PROPERTIES]; /* in a record */
    for (uint32_t i = 0; i < properties; ++i) {
        places[i] = (uint8_t)g->properties[i];
    }
    memset(to, 0, properties * sizeof *to);
    const tit_learned_record *end = g->samples->records + b->first + b->count;
    for (const tit_learned_record *r = end - b->count; r < end; ++r) {
        uint16_t *count = &to[0][0][r->classes[predictor]];
        for (uint32_t i = 0; i < properties; ++i, count += STEPS * CLASSES) {
            count[(size_t)r->steps[places[i]] * CLASSES] += 1U;
        }
    }
}

static void take_tables(const grower *g, table *from, table *less) {
    uint16_t *a = from[0][0];
    const uint16_t *b = less[0][0];
    for (size_t i = 0; i < (size_t)g->property_count * STEPS * CLASSES; ++i) {
        a[i] = (uint16_t)(a[i] - b[i]);
    }
}

/* Looks for the question that saves most: at all properties with one predictor, and at the best of them with more. */
static void find_question(grower *g, branch *b) {
    question tried[TIT_LEARNED_PROPERTIES];
    sides priced[TIT_LEARNED_PROPERTIES];
    table *tables = b->tables;
    for (uint32_t i = 0; i < g->property_count; ++i) {
        const uint32_t cuts = g->samples->cut_counts[g->properties[i]];
        for (uint32_t k = 0; k < cuts; ++k) {
            priced[i].below[k] = FLT_MAX;
            priced[i].above[k] = FLT_MAX;
        }
        (g->is_fast ? price_table_fast : price_table_plainly)(tables[i], cuts, b->classes[b->counted], b->count,
                                                              &priced[i]);
        tried[i] = best_cut(&priced[i], g->properties[i], cuts, b->count);
    }
    const uint32_t other = (b->best[0] != b->counted) ? b->best[0] : b->best[1];
    question best = {.bits = FLT_MAX};
    for (uint32_t round = 0; round < TRIED_AGAIN && round < g->property_count; ++round) {
        uint32_t first = 0;
        for (uint32_t i = 1; i < g->property_count; ++i) {
            first = (tried[i].bits < tried[first].bits) ? i : first;
        }
        question q = tried[first];
        tried[first].bits = FLT_MAX;
        if (q.bits == FLT_MAX) {
            break;
        }
        if (b->count <= LOOKED_AT_AGAIN) {
            memset(g->spare, 0, sizeof g->spare);
            const tit_learned_record *end = g->samples->records + b->first + b->count;
            for (const tit_learned_record *r = end - b->count; r < end; ++r) {
                g->spare[r->steps[q.property]][r->classes[other]] += 1U;
            }
            const uint32_t cuts = g->samples->cut_counts[q.property];
            (g->is_fast ? price_table_fast : price_table_plainly)(g->spare, cuts, b->classes[other], b->count,
                                                                  &priced[first]);
            q = best_cut(&priced[first], q.property, cuts, b->count);
        }
        best = (q.bits < best.bits) ? q : best;
    }
    b->question = best;
    b->gain = b->bits - g->need - best.bits;
    b->gain = (b->gain > 0.0F) ? b->gain : 0.0F;
}

static void count_classes(const grower *g, branch *b) {
    memset(b->classes, 0, sizeof b->classes);
    const tit_learned_record *end = g->samples->records + b->first + b->count;
    for (const tit_learned_record *r = end - b->count; r < end; ++r) {
        for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
            b->classes[p][r->classes[p]] += 1U;
        }
    }
}

static void choose_predictors(branch *b) {
    float bits[TIT_LEARNED_PREDICTORS];
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        bits[p] = cost_of(b->classes[p], b->count);
    }
    for (uint32_t i = 0; i < BEST; ++i) {
        uint32_t best = 0;
        for (uint32_t p = 1; p < TIT_LEARNED_PREDICTORS; ++p) {
            best = (bits[p] < bits[best]) ? p : best;
        }
        b->best[i] = best;
        b->bits = (i == 0U) ? bits[best] : b->bits;
        bits[best] = FLT_MAX;
    }
    b->gain = 0.0F;
}

static bool may_be_divided(const grower *g, const branch *b) {
    return b->count >= LEAST_SAMPLES && b->depth < MOST_DEPTH && b->bits > g->need;
}

/*
 * Puts the records up to a cut in front of the others, and returns how many there are. Each is moved whether it has to
 * be or not, as processors cannot guess which ones have to.
 */
static uint32_t divide(tit_learned_record *records, uint32_t count, uint32_t property, uint32_t cut) {
    uint32_t low = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const tit_learned_record r = records[i];
        records[i] = records[low];
        records[low] = r;
        low += r.steps[property] <= cut;
    }
    return low;
}

/* Finds the questions of two new branches with the tables of the one that they were, which the larger one takes on. */
static void look_at_both(grower *g, branch *small, branch *large) {
    const uint32_t predictor = large->counted;
    const bool looks_at_large = may_be_divided(g, large);
    const bool looks_at_small = may_be_divided(g, small);
    const bool stays = cost_of(large->classes[predictor], large->count) <= STAYS * large->bits;
    small->counted = looks_at_small ? small->best[0] : predictor;
    small->tables = looks_at_small ? new_tables(g) : NULL;
    const bool is_taken_off = looks_at_large && stays;
    const bool is_other = is_taken_off && (!looks_at_small || small->counted != predictor);
    if (is_other && g->others == NULL) {
        g->others = new_tables(g);
    }
    if (g->failed) {
        return;
    }
    if (looks_at_small) {
        fill_tables(g, small, small->counted, small->tables);
    }
    if (is_other) {
        fill_tables(g, small, predictor, g->others);
    }
    if (is_taken_off) {
        take_tables(g, large->tables, is_other ? g->others : small->tables);
    } else if (looks_at_large) {
        large->counted = large->best[0];
        fill_tables(g, large, large->counted, large->tables);
    }
    if (looks_at_large) {
        find_question(g, large);
    }
    if (looks_at_small) {
        find_question(g, small);
    }
    if (large->gain <= 0.0F) {
        drop_tables(large);
    }
    if (small->gain <= 0.0F) {
        drop_tables(small);
    }
}

/* Notes what a node needs to know of its branch if it stays a leaf. */
static void note_branch(grower *g, const branch *b) {
    g->nodes[b->node] = (grown_node){.first = b->first, .count = b->count, .turn = NEVER_ASKED};
    memcpy(g->nodes[b->node].best, b->best, sizeof b->best);
}

/* Puts a question to a branch, which becomes the part below the cut; the part above it is a new one. */
static void split(grower *g, branch *b) {
    branch *below = b;
    branch *above = &g->branches[g->count];
    const question q = b->question;
    const uint32_t count = b->count;
    const uint32_t low = divide(g->samples->records + b->first, count, q.property, q.cut);
    grown_node *node = &g->nodes[b->node];
    node->turn = g->count - 1U;
    node->property = q.property;
    node->cut = q.cut;
    node->below = g->node_count;
    node->above = g->node_count + 1U;
    g->gains[node->turn] = b->gain * g->samples->share;
    *above = *b;
    above->tables = NULL;
    g->count += 1U;
    above->first += low;
    above->count = count - low;
    above->depth += 1U;
    above->node = node->above;
    below->count = low;
    below->depth += 1U;
    below->node = node->below;
    g->node_count += 2U;
    branch *small = (low < count - low) ? below : above;
    branch *large = (small == below) ? above : below;
    if (large != b) { /* the tables stay with the larger one */
        large->tables = small->tables;
        small->tables = NULL;
    }
    count_classes(g, small);
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        for (uint32_t i = 0; i < CLASSES; ++i) {
            large->classes[p][i] -= small->classes[p][i];
        }
    }
    choose_predictors(small);
    choose_predictors(large);
    note_branch(g, small);
    note_branch(g, large);
    look_at_both(g, small, large);
}

static void grow(grower *g) {
    branch *all = &g->branches[0];
    *all = (branch){.count = g->samples->count};
    g->count = 1;
    g->node_count = 1;
    count_classes(g, all);
    choose_predictors(all);
    note_branch(g, all);
    if (g->property_count > 0U && may_be_divided(g, all)) {
        all->tables = new_tables(g);
        if (g->failed) {
            return;
        }
        all->counted = all->best[0];
        fill_tables(g, all, all->counted, all->tables);
        find_question(g, all);
    }
    while (g->count < g->most && !g->failed) {
        branch *best = all;
        for (uint32_t i = 1; i < g->count; ++i) {
            best = (g->branches[i].gain > best->gain) ? &g->branches[i] : best;
        }
        if (best->gain <= 0.0F) {
            break;
        }
        split(g, best);
    }
    for (uint32_t i = 0; i < g->count; ++i) {
        drop_tables(&g->branches[i]);
    }
    tit_drop(g->others);
}

/* How often each number comes that a predictor leaves of some samples. */
typedef struct number_counts {
    uint32_t *uses; /* of every number, all zero between two leaves */
    uint16_t *seen; /* those that come at all, in the order in which they do */
    uint32_t count;
} number_counts;

static void count_numbers(number_counts *c, const uint16_t *numbers, const tit_learned_record *records,
                          uint32_t count) {
    c->count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = numbers[records[i].number];
        c->seen[c->count] = (uint16_t)number;
        c->count += (c->uses[number] == 0U) ? 1U : 0U;
        c->uses[number] += 1U;
    }
}

static void clear_numbers(const number_counts *c) {
    for (uint32_t i = 0; i < c->count; ++i) {
        c->uses[c->seen[i]] = 0;
    }
}

static uint32_t most_common(const number_counts *c) {
    uint32_t best = c->seen[0];
    for (uint32_t i = 1; i < c->count; ++i) {
        const uint32_t number = c->seen[i];
        const bool is_tied = c->uses[number] == c->uses[best] && number < best;
        best = (c->uses[number] > c->uses[best] || is_tied) ? number : best;
    }
    return best;
}

static int32_t unfold(uint32_t number) {
    return (int32_t)(number >> 1U) ^ -(int32_t)(number & 1U);
}

static uint32_t extra_bits(uint32_t token) {
    const uint32_t whole = 1U << exact.split;
    return (token < whole) ? 0U : exact.split - 1U + (token - whole) / 2U;
}

/* What the numbers of a leaf of so many samples take when an offset is taken off each. */
static float offset_bits(const number_counts *c, uint32_t count, int32_t offset) {
    uint32_t counts[TOKENS] = {0};
    for (uint32_t i = 0; i < c->count; ++i) {
        const uint32_t number = tit_pack_signed(unfold(c->seen[i]) - offset);
        counts[tit_tokenize(exact, number).token] += c->uses[c->seen[i]];
    }
    float bits = total_bits(count);
    for (uint32_t t = 0; t < TOKENS; ++t) {
        if (counts[t] > 0U) {
            const float log = tit_log2(counts[t]);
            bits += (float)counts[t] * ((float)extra_bits(t) - log) + TOKEN_BITS + LOG_SHARE * log;
        }
    }
    return bits;
}

/* What is put together from the parts. */
typedef struct joiner {
    grower *parts[TIT_LEARNED_PARTS];
    uint32_t count;
    uint32_t most; /* leaves of a part */
    tit_learned_tree *out;
    tit_pool *pool; /* or null */
    _Atomic bool failed;
    tit_learned_samples *samples;
} joiner;

/*
 * Chooses what a leaf says. The number that comes most often is taken off all, so that leaves of different numbers are
 * alike. Where the samples are a part of all, that is only tried without a predictor, which it helps most.
 */
static void choose_leaf(const tit_learned_samples *s, number_counts *c, grown_node *n) {
    const tit_learned_record *records = s->records + n->first;
    n->bits = FLT_MAX;
    for (uint32_t k = 0; k <= BEST; ++k) {
        const uint32_t p = (k < BEST) ? n->best[k] : (uint32_t)TIT_PREDICT_ZERO;
        const bool is_offset = k == BEST || s->share <= 1.0F;
        count_numbers(c, s->numbers + (size_t)p * s->stride, records, n->count);
        const int32_t offsets[2] = {0, is_offset ? unfold(most_common(c)) : 0};
        for (uint32_t i = (k == BEST && offsets[1] != 0) ? 1U : 0U; i < ((offsets[1] != 0) ? 2U : 1U); ++i) {
            const float own = (i == 0U) ? 0.0F : 4.0F + 2.0F * tit_log2(tit_pack_signed(offsets[1]));
            const float bits = own + offset_bits(c, n->count, offsets[i]);
            if (bits < n->bits) {
                n->bits = bits;
                n->predictor = p;
                n->offset = offsets[i];
            }
        }
        clear_numbers(c);
    }
}

static uint32_t largest_number(const tit_learned_samples *s) {
    uint16_t largest = 0;
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        const uint16_t *numbers = s->numbers + (size_t)p * s->stride;
        for (uint32_t i = 0; i < s->count; ++i) {
            largest = (numbers[i] > largest) ? numbers[i] : largest;
        }
    }
    return largest;
}

/* Chooses for all leaves of a part that are left when it is known how many questions are asked. */
static void choose_leaves(void *context, uint32_t worker, uint32_t index) {
    joiner *j = context;
    grower *g = j->parts[index];
    const uint32_t numbers = largest_number(g->samples) + 1U;
    number_counts counts = {
        .uses = tit_new_zeroed(numbers, sizeof *counts.uses),
        .seen = tit_new((numbers + 1U) * sizeof *counts.seen), /* and a place that is written to in vain */
    };
    const bool ok = counts.uses != NULL && counts.seen != NULL;
    (void)worker;
    for (uint32_t i = 0; ok && i < g->node_count; ++i) {
        grown_node *n = &g->nodes[i];
        if (n->turn < g->taken) {
            g->nodes[n->below].is_left = true;
            g->nodes[n->above].is_left = true;
        } else if (i == 0U || n->is_left) {
            choose_leaf(g->samples, &counts, n);
        }
    }
    if (!ok) {
        atomic_store(&j->failed, true);
    }
    tit_drop(counts.uses);
    tit_drop(counts.seen);
}

/* Adds what is under a node, that below a question first, and returns where it begins. */
static uint32_t add_node(const joiner *j, const grower *g, uint32_t index) {
    const grown_node *n = &g->nodes[index];
    if (n->turn >= g->taken) {
        j->out->bits += n->bits * g->samples->share;
        j->out->leaves += 1U;
        return tit_add_leaf(&j->out->tree, (tit_predictor)n->predictor, n->offset, 0U);
    }
    tit_tree *tree = &j->out->tree;
    const uint32_t node = tit_add_question(tree, (tit_property)n->property, g->samples->cuts[n->property][n->cut]);
    const uint32_t below = add_node(j, g, n->below);
    const uint32_t above = add_node(j, g, n->above);
    tree->nodes[node].data.question.below = (uint16_t)below;
    tree->nodes[node].data.question.above = (uint16_t)above;
    return node;
}

/* Decides how many questions of each part are worth their leaves, as if all had been grown as one tree. */
static void share_leaves(joiner *j, uint32_t most) {
    for (uint32_t leaves = j->count; leaves < most; ++leaves) {
        grower *best = NULL;
        for (uint32_t i = 0; i < j->count; ++i) {
            grower *g = j->parts[i];
            if (g->taken + 1U < g->count && (best == NULL || g->gains[g->taken] > best->gains[best->taken])) {
                best = g;
            }
        }
        if (best == NULL) {
            break;
        }
        best->taken += 1U;
    }
}

static bool asks_only_before(const tit_tree *tree, uint32_t node) {
    const tit_node *n = &tree->nodes[node];
    return n->property == TIT_LEAF || (n->property >= TIT_BEFORE && asks_only_before(tree, n->data.question.below) &&
                                       asks_only_before(tree, n->data.question.above));
}

/*
 * Adds the branches of all parts, that of the first channel lowest. jxl-oxide 0.12 loses the channel before when a
 * branch asks about nothing else, so another question comes first there, which none is above.
 */
static void join_parts(const joiner *j) {
    tit_tree *tree = &j->out->tree;
    for (uint32_t i = 0; i < j->count; ++i) {
        const bool is_last = i + 1U == j->count;
        const uint32_t channel = is_last ? 0U : tit_add_question(tree, TIT_CHANNEL, (int32_t)i);
        const uint32_t guard = tree->count;
        j->out->first[i] = (uint16_t)j->out->leaves;
        uint32_t root = add_node(j, j->parts[i], 0U);
        j->out->roots[i] = (uint16_t)root;
        if (i > 0U && tree->nodes[root].property != TIT_LEAF && asks_only_before(tree, root)) {
            const uint32_t moved = tree->count++;
            uint32_t leaf = moved;
            tree->nodes[moved] = tree->nodes[root];
            while (tree->nodes[leaf].property != TIT_LEAF) {
                leaf = tree->nodes[leaf].data.question.below;
            }
            tree->nodes[guard] = (tit_node){
                .property = TIT_LEFT,
                .data.question = {.threshold = BEYOND_ALL, .below = (uint16_t)moved, .above = (uint16_t)leaf},
            };
            j->out->roots[i] = (uint16_t)moved;
        }
        if (!is_last) {
            tree->nodes[channel].data.question.below = (uint16_t)root;
            tree->nodes[channel].data.question.above = (uint16_t)tree->count;
        }
    }
}

static void grow_part(void *context, uint32_t worker, uint32_t index) {
    joiner *j = context;
    tit_learned_samples *samples = &j->samples[index];
    grower *g = tit_new_zeroed(1, sizeof *g);
    (void)worker;
    j->parts[index] = g;
    if (g == NULL) {
        atomic_store(&j->failed, true);
        return;
    }
    g->samples = samples;
    g->most = (j->most < TIT_LEARNED_LEAVES) ? j->most : TIT_LEARNED_LEAVES;
    g->is_fast = !samples->plain;
    g->need = QUESTION_BITS / samples->share;
    g->need = (samples->share > 1.0F && g->need < LEAST_SAVED) ? LEAST_SAVED : g->need;
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((samples->properties >> p & 1U) != 0U) {
            g->properties[g->property_count++] = p;
        }
    }
    grow(g);
    if (g->failed) {
        atomic_store(&j->failed, true);
    }
}

/* Does something for every part. False when memory ran out. */
static bool run_parts(joiner *j, tit_task task) {
    if (j->pool != NULL) {
        tit_pool_run(j->pool, j->count, task, j);
    }
    for (uint32_t i = 0; j->pool == NULL && i < j->count; ++i) {
        task(j, 0U, i);
    }
    return !atomic_load(&j->failed);
}

tit_learned_tree *tit_learned_grow(tit_learned_samples *parts, uint32_t count, uint32_t most, tit_pool *pool) {
    joiner j = {
        .count = count,
        .most = most + 1U - count, /* each has one leaf at least */
        .samples = parts,
        .pool = pool,
    };
    j.out = tit_new_zeroed(1, sizeof *j.out);
    bool ok = j.out != NULL && run_parts(&j, grow_part);
    if (ok) {
        share_leaves(&j, most);
        ok = run_parts(&j, choose_leaves);
    }
    if (ok) {
        join_parts(&j);
    }
    for (uint32_t i = 0; i < count; ++i) {
        tit_drop(j.parts[i]);
    }
    if (!ok) {
        tit_drop(j.out);
        return NULL;
    }
    return j.out;
}

void tit_learned_tree_close(tit_learned_tree *tree) {
    tit_drop(tree);
}
