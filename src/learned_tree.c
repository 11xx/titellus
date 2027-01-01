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
    NUMBERS = 1 << 16,
    WIDTH = 8, /* of the vectors, however the processor makes them up; sums depend on it */
    HALVES = TIT_LEARNED_CLASSES / WIDTH,
    STEPS = TIT_LEARNED_CUTS + 1,
    CLASSES = TIT_LEARNED_CLASSES,
    TOKENS = 48,
    NOTHING = -1,
    NEVER_ASKED = TIT_LEARNED_LEAVES,
    BEYOND_ALL = TIT_LEARNED_LARGEST - 1, /* no sample is above it */
};

static const float QUESTION_BITS = 30.0F; /* what a question has to save */
static const float LEAST_SAVED = 7.0F; /* and what of that in the samples alone, where these are a part */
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
    float bits; /* that the best one leaves */
    question question; /* the one that saves most, */
    float gain; /* so many bits of the samples, or 0 */
    int32_t tables; /* a place for them, or NOTHING */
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
    table *tables; /* those of all properties, for the best predictor of a branch, once for each place */
    table spare; /* for another predictor */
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

static table *tables_of(const grower *g, const branch *b) {
    return g->tables + (size_t)b->tables * g->property_count;
}

/* Counts the classes of a branch by the steps of all properties. */
static void fill_tables(const grower *g, const branch *b, uint32_t predictor, table *to) {
    const uint32_t properties = g->property_count;
    memset(to, 0, properties * sizeof *to);
    const tit_learned_record *end = g->samples->records + b->first + b->count;
    for (const tit_learned_record *r = end - b->count; r < end; ++r) {
        const uint32_t class = r->classes[predictor];
        for (uint32_t i = 0; i < properties; ++i) {
            to[i][r->steps[g->properties[i]]][class] += 1U;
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
    table *tables = tables_of(g, b);
    for (uint32_t i = 0; i < g->property_count; ++i) {
        const uint32_t cuts = g->samples->cut_counts[g->properties[i]];
        for (uint32_t k = 0; k < cuts; ++k) {
            priced[i].below[k] = FLT_MAX;
            priced[i].above[k] = FLT_MAX;
        }
        (g->is_fast ? price_table_fast : price_table_plainly)(tables[i], cuts, b->classes[b->best[0]], b->count,
                                                              &priced[i]);
        tried[i] = best_cut(&priced[i], g->properties[i], cuts, b->count);
    }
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
                g->spare[r->steps[q.property]][r->classes[b->best[1]]] += 1U;
            }
            const uint32_t cuts = g->samples->cut_counts[q.property];
            (g->is_fast ? price_table_fast : price_table_plainly)(g->spare, cuts, b->classes[b->best[1]], b->count,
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

/* Puts the records up to a cut in front of the others, and returns how many there are. */
static uint32_t divide(tit_learned_record *records, uint32_t count, uint32_t property, uint32_t cut) {
    uint32_t low = 0;
    uint32_t high = count;
    while (low < high) {
        const tit_learned_record r = records[low];
        if (r.steps[property] <= cut) {
            low += 1U;
        } else {
            high -= 1U;
            records[low] = records[high];
            records[high] = r;
        }
    }
    return low;
}

/* Finds the questions of two new branches with the tables of the one that they were, which the larger one takes on. */
static void look_at_both(grower *g, branch *small, branch *large, uint32_t predictor) {
    const bool looks_at_large = may_be_divided(g, large);
    const bool looks_at_small = may_be_divided(g, small);
    if (looks_at_small || (looks_at_large && large->best[0] == predictor)) {
        fill_tables(g, small, looks_at_small ? small->best[0] : predictor, tables_of(g, small));
    }
    if (looks_at_large) {
        table *tables = tables_of(g, large);
        if (large->best[0] != predictor) {
            fill_tables(g, large, large->best[0], tables);
        } else if (!looks_at_small || small->best[0] == predictor) {
            take_tables(g, tables, tables_of(g, small));
        } else {
            table *other = g->tables + (size_t)g->most * g->property_count;
            fill_tables(g, small, predictor, other);
            take_tables(g, tables, other);
        }
        find_question(g, large);
    }
    if (looks_at_small) {
        find_question(g, small);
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
    const uint32_t predictor = b->best[0];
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
    above->tables = (int32_t)g->count;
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
        const int32_t tables = small->tables;
        small->tables = large->tables;
        large->tables = tables;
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
    look_at_both(g, small, large, predictor);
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
        fill_tables(g, all, all->best[0], tables_of(g, all));
        find_question(g, all);
    }
    while (g->count < g->most) {
        branch *best = all;
        for (uint32_t i = 1; i < g->count; ++i) {
            best = (g->branches[i].gain > best->gain) ? &g->branches[i] : best;
        }
        if (best->gain <= 0.0F) {
            break;
        }
        split(g, best);
    }
}

/* The number that comes most often in a leaf with a predictor. */
static uint32_t most_common(uint32_t *uses_of, const uint16_t *numbers, const tit_learned_record *records,
                            uint32_t count) {
    uint32_t best = 0;
    uint32_t most = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = numbers[records[i].number];
        const uint32_t uses = ++uses_of[number];
        if (uses > most || (uses == most && number < best)) {
            most = uses;
            best = number;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        uses_of[numbers[records[i].number]] = 0;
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

/* What the numbers of a leaf take when an offset is taken off each. */
static float offset_bits(const uint16_t *numbers, const tit_learned_record *records, uint32_t count, int32_t offset) {
    uint32_t counts[TOKENS] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = tit_pack_signed(unfold(numbers[records[i].number]) - offset);
        counts[tit_tokenize(exact, number).token] += 1U;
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
    tit_learned_tree *out;
    uint32_t *uses; /* of each number, for the leaf at hand */
    _Atomic bool failed;
    tit_learned_samples *samples;
} joiner;

/* Adds a leaf. The number that comes most often is taken off all, so that leaves of different numbers are alike. */
static uint32_t add_leaf(const joiner *j, const grower *g, const grown_node *n) {
    const tit_learned_samples *s = g->samples;
    const tit_learned_record *records = s->records + n->first;
    float least = FLT_MAX;
    uint32_t predictor = 0;
    int32_t offset = 0;
    for (uint32_t k = 0; k <= BEST; ++k) {
        const uint32_t p = (k < BEST) ? n->best[k] : (uint32_t)TIT_PREDICT_ZERO; /* which offsets help most */
        const uint16_t *numbers = s->numbers + (size_t)p * s->stride;
        const int32_t offsets[2] = {0, unfold(most_common(j->uses, numbers, records, n->count))};
        for (uint32_t i = 0; i < ((offsets[1] != 0) ? 2U : 1U); ++i) {
            const float own = (i == 0U) ? 0.0F : 4.0F + 2.0F * tit_log2(tit_pack_signed(offsets[1]));
            const float bits = own + offset_bits(numbers, records, n->count, offsets[i]);
            if (bits < least) {
                least = bits;
                predictor = p;
                offset = offsets[i];
            }
        }
    }
    const uint16_t *numbers = s->numbers + (size_t)predictor * s->stride;
    uint32_t *counts = j->out->counts[j->out->leaves];
    for (uint32_t i = 0; i < n->count; ++i) {
        const uint32_t number = tit_pack_signed(unfold(numbers[records[i].number]) - offset);
        const uint32_t counted = (number < TIT_LEARNED_COUNTED) ? number : TIT_LEARNED_COUNTED - 1U;
        counts[tit_tokenize(tit_learned_config, counted).token] += 1U;
    }
    j->out->bits += least * s->share;
    return tit_add_leaf(&j->out->tree, (tit_predictor)predictor, offset, (uint8_t)j->out->leaves++);
}

/* Adds what is under a node, that below a question first, and returns where it begins. */
static uint32_t add_node(const joiner *j, const grower *g, uint32_t index) {
    const grown_node *n = &g->nodes[index];
    if (n->turn >= g->taken) {
        return add_leaf(j, g, n);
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
static void share_leaves(joiner *j) {
    for (uint32_t leaves = j->count; leaves < TIT_LEARNED_LEAVES; ++leaves) {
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
    g->most = TIT_LEARNED_LEAVES + 1U - j->count; /* each of the others has one at least */
    g->is_fast = !samples->plain;
    g->need = QUESTION_BITS / samples->share;
    g->need = (samples->share > 1.0F && g->need < LEAST_SAVED) ? LEAST_SAVED : g->need;
    for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
        if ((samples->properties >> p & 1U) != 0U) {
            g->properties[g->property_count++] = p;
        }
    }
    g->tables = tit_new((size_t)(g->most + 1U) * (g->property_count + 1U) * sizeof *g->tables);
    if (g->tables == NULL) {
        atomic_store(&j->failed, true);
        return;
    }
    grow(g);
    tit_drop(g->tables);
    g->tables = NULL;
}

tit_learned_tree *tit_learned_grow(tit_learned_samples *parts, uint32_t count, tit_pool *pool) {
    joiner j = {.count = count, .samples = parts};
    j.out = tit_new_zeroed(1, sizeof *j.out);
    j.uses = tit_new_zeroed(NUMBERS, sizeof *j.uses);
    bool ok = j.out != NULL && j.uses != NULL;
    if (ok && pool != NULL) {
        tit_pool_run(pool, count, grow_part, &j);
    }
    for (uint32_t i = 0; ok && pool == NULL && i < count; ++i) {
        grow_part(&j, 0U, i);
    }
    ok = ok && !atomic_load(&j.failed);
    if (ok) {
        share_leaves(&j);
        join_parts(&j);
    }
    for (uint32_t i = 0; i < count; ++i) {
        tit_drop(j.parts[i]);
    }
    tit_drop(j.uses);
    if (!ok) {
        tit_drop(j.out);
        return NULL;
    }
    return j.out;
}

void tit_learned_tree_close(tit_learned_tree *tree) {
    tit_drop(tree);
}
