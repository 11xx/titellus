#include "drawing_tree.h"

#include <stdatomic.h>
#include <string.h>

#include "cpu.h"
#include "indexed.h"
#include "logarithm.h"
#include "memory.h"

enum {
    KIND_BITS = TIT_BOX_KIND_BITS,
    LEVELS = TIT_BOX_LEVELS,
    TOKENS = TIT_BOX_TOKENS,
    LANES = 8, /* tokens that are counted together */
    LEAF_BITS = 24, /* what a split has to save, in counted numbers */
    APART = 16, /* leaves that a branch may have for its halves to be worth a thread each */
};

/* What a pixel can be written as: its place, or its change from the one to the left or the one above. */
static const uint8_t guess_predictors[TIT_GUESSES] = {TIT_PREDICT_ZERO, TIT_PREDICT_LEFT, TIT_PREDICT_UP};

/* A box of boxes: known kinds with bits that are open, and ranges of the two levels. */
typedef struct branch {
    uint32_t known;
    uint32_t open_bits;
    uint32_t left[2]; /* from the first level to before the second */
    uint32_t up[2];
} branch;

/* The question that saves the most, as the number of a kind's bit, or KIND_BITS for left and one more for up. */
typedef struct split {
    float cost;
    uint32_t question;
    uint32_t level; /* the first one above the threshold */
} split;

/* A branch with what was found out about it: its split, or the numbers of its leaf. */
typedef struct twig {
    branch branch;
    uint32_t room; /* for leaves */
    struct twig *halves; /* low and high, or null for a leaf */
    split split;
    float cost;
    uint32_t guess;
    uint32_t counts[TOKENS];
} twig;

typedef struct grower {
    tit_pool *pool;
    tit_box_sums *sums;
    uint32_t sum_count;
    uint32_t tokens; /* those behind never occur; a multiple of LANES */
    bool is_empty[TIT_BOXES];
    _Atomic uint32_t used; /* a bit for each LANES tokens */
    _Atomic bool failed;
} grower;

static uint32_t extra_bits(uint32_t token) {
    const uint32_t whole = 1U << tit_indexed_config.split;
    const uint32_t kept = (uint32_t)tit_indexed_config.msb + tit_indexed_config.lsb;
    return (token < whole) ? 0U : tit_indexed_config.split - kept + ((token - whole) >> kept);
}

static inline __attribute__((always_inline)) void add_some(tit_guess_counts *restrict sum,
                                                           const tit_guess_counts *restrict more, uint32_t tokens) {
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        for (uint32_t t = 0; t < tokens; t += LANES) {
            for (uint32_t k = 0; k < LANES; ++k) {
                sum->of[i][t + k] += more->of[i][t + k];
            }
        }
    }
}

static inline __attribute__((always_inline)) void
take_some(tit_guess_counts *restrict rest, const tit_guess_counts *all, const tit_guess_counts *part, uint32_t tokens) {
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        for (uint32_t t = 0; t < tokens; t += LANES) {
            for (uint32_t k = 0; k < LANES; ++k) {
                rest->of[i][t + k] = all->of[i][t + k] - part->of[i][t + k];
            }
        }
    }
}

#if TIT_X86
TIT_AVX2 static void add_some_avx2(tit_guess_counts *sum, const tit_guess_counts *more, uint32_t tokens) {
    add_some(sum, more, tokens);
}

TIT_AVX2 static void take_some_avx2(tit_guess_counts *rest, const tit_guess_counts *all, const tit_guess_counts *part,
                                    uint32_t tokens) {
    take_some(rest, all, part, tokens);
}
#endif

static void add_counts(tit_guess_counts *sum, const tit_guess_counts *more, uint32_t tokens) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        add_some_avx2(sum, more, tokens);
        return;
    }
#endif
    add_some(sum, more, tokens);
}

/* Sets rest to what is left of all without a part. */
static void take_counts(tit_guess_counts *rest, const tit_guess_counts *all, const tit_guess_counts *part,
                        uint32_t tokens) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        take_some_avx2(rest, all, part, tokens);
        return;
    }
#endif
    take_some(rest, all, part, tokens);
}

/* All guesses count the same pixels. */
static bool is_empty(const tit_guess_counts *counts, uint32_t tokens) {
    uint32_t any = 0;
    for (uint32_t t = 0; t < tokens; ++t) {
        any |= counts->of[0][t];
    }
    return any == 0U;
}

/* What the numbers of a leaf take with the best of the guesses. */
static float leaf_cost(const tit_guess_counts *counts, uint32_t tokens, uint32_t *guess) {
    float least = 0.0F;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        uint32_t raw = 0;
        for (uint32_t t = 1U << tit_indexed_config.split; t < tokens; ++t) {
            raw += counts->of[i][t] * extra_bits(t);
        }
        const float bits = tit_counts_cost(counts->of[i], tokens) + (float)raw;
        if (i == 0U || bits < least) {
            least = bits;
            *guess = i;
        }
    }
    return least;
}

/* The counts of a branch, by each answer that could split it. */
typedef struct branch_counts {
    tit_guess_counts all;
    tit_guess_counts kinds[KIND_BITS]; /* where the neighbours are alike */
    tit_guess_counts left[LEVELS];
    tit_guess_counts up[LEVELS];
} branch_counts;

static void sum_branch(const grower *g, const branch *b, branch_counts *sums) {
    memset(sums, 0, sizeof *sums);
    for (uint32_t up = b->up[0]; up < b->up[1]; ++up) {
        for (uint32_t left = b->left[0]; left < b->left[1]; ++left) {
            tit_guess_counts both = {0};
            bool any = false;
            for (uint32_t more = b->open_bits;; more = (more - 1U) & b->open_bits) {
                const uint32_t kind = b->known | more;
                const uint32_t box = (up * LEVELS + left) << KIND_BITS | kind;
                if (!g->is_empty[box]) {
                    const tit_guess_counts *counts = &g->sums->boxes[box];
                    any = true;
                    add_counts(&both, counts, g->tokens);
                    for (uint32_t q = 0; q < KIND_BITS; ++q) {
                        if ((b->open_bits & kind) >> q & 1U) {
                            add_counts(&sums->kinds[q], counts, g->tokens);
                        }
                    }
                }
                if (more == 0U) {
                    break;
                }
            }
            if (any) {
                add_counts(&sums->left[left], &both, g->tokens);
                add_counts(&sums->up[up], &both, g->tokens);
            }
        }
        add_counts(&sums->all, &sums->up[up], g->tokens);
    }
}

/* A split that leaves one side empty saves nothing. */
static void try_split(const grower *g, const tit_guess_counts *all, const tit_guess_counts *part, split way,
                      split *best) {
    tit_guess_counts rest;
    take_counts(&rest, all, part, g->tokens);
    if (is_empty(part, g->tokens) || is_empty(&rest, g->tokens)) {
        return;
    }
    uint32_t unused = 0;
    way.cost = leaf_cost(part, g->tokens, &unused);
    if (way.cost < best->cost) {
        way.cost += leaf_cost(&rest, g->tokens, &unused);
        *best = (way.cost < best->cost) ? way : *best;
    }
}

static void try_levels(const grower *g, const tit_guess_counts *levels, const uint32_t range[2],
                       const tit_guess_counts *all, uint32_t question, split *best) {
    tit_guess_counts below = {0};
    for (uint32_t level = range[0] + 1U; level < range[1]; ++level) {
        if (!is_empty(&levels[level - 1U], g->tokens)) { /* or it would cost what the one before does */
            add_counts(&below, &levels[level - 1U], g->tokens);
            try_split(g, all, &below, (split){.question = question, .level = level}, best);
        }
    }
}

static void plan_half(void *context, uint32_t worker, uint32_t index);

typedef struct halves_work {
    grower *g;
    twig *parent;
} halves_work;

/* Splits a branch and what comes of it as long as that pays. */
static void plan_twig(grower *g, twig *t) {
    branch_counts *sums = tit_new(sizeof *sums);
    if (sums == NULL) {
        atomic_store(&g->failed, true);
        return;
    }
    const branch *b = &t->branch;
    sum_branch(g, b, sums);
    t->cost = leaf_cost(&sums->all, g->tokens, &t->guess);
    t->split = (split){.cost = t->cost - (float)LEAF_BITS};
    bool splits = false;
    if (t->room > 1U && t->cost > (float)LEAF_BITS) {
        const float limit = t->split.cost;
        for (uint32_t q = 0; q < KIND_BITS; ++q) {
            if ((b->open_bits >> q & 1U) != 0U) {
                try_split(g, &sums->all, &sums->kinds[q], (split){.question = q}, &t->split);
            }
        }
        try_levels(g, sums->left, b->left, &sums->all, KIND_BITS, &t->split);
        try_levels(g, sums->up, b->up, &sums->all, KIND_BITS + 1U, &t->split);
        splits = t->split.cost < limit;
    }
    memcpy(t->counts, sums->all.of[t->guess], sizeof t->counts);
    tit_drop(sums);
    if (!splits) {
        return;
    }
    t->halves = tit_new_zeroed(2U, sizeof *t->halves);
    if (t->halves == NULL) {
        atomic_store(&g->failed, true);
        return;
    }
    halves_work w = {.g = g, .parent = t};
    if (t->room >= APART) {
        tit_pool_run(g->pool, 2U, plan_half, &w);
    } else {
        plan_half(&w, 0U, 0U);
        plan_half(&w, 0U, 1U);
    }
}

/* The half of the lower answers, or the other one. */
static void plan_half(void *context, uint32_t worker, uint32_t index) {
    const halves_work *w = context;
    const twig *t = w->parent;
    twig *half = &t->halves[index];
    const uint32_t less = t->room / 2U;
    (void)worker;
    half->branch = t->branch;
    if (t->split.question < KIND_BITS) {
        const uint32_t bit = 1U << t->split.question;
        half->branch.open_bits &= ~bit;
        half->branch.known |= (index == 1U) ? bit : 0U;
        half->room = (index == 0U) ? less : t->room - less;
    } else {
        uint32_t *range = (t->split.question == KIND_BITS) ? half->branch.left : half->branch.up;
        range[1U - index] = t->split.level;
        half->room = (index == 1U) ? less : t->room - less;
    }
    plan_twig(w->g, half);
}

/* As the tree is written, where unlike neighbours lead to the same branch twice. */
static uint32_t count_written(const twig *t) {
    if (t->halves == NULL) {
        return 1U;
    }
    const uint32_t uses = (t->split.question < KIND_BITS) ? 2U : 1U;
    return uses * count_written(&t->halves[0]) + count_written(&t->halves[1]);
}

static void drop_halves(twig *t) {
    if (t->halves != NULL) {
        drop_halves(&t->halves[0]);
        drop_halves(&t->halves[1]);
        tit_drop(t->halves);
        t->halves = NULL;
    }
}

/* What the planned branches are written to. */
typedef struct planter {
    tit_tree *tree;
    tit_drawing_leaves *leaves;
    uint32_t context;
} planter;

static uint16_t add_leaf(const planter *p, const twig *t) {
    const branch *b = &t->branch;
    tit_drawing_leaves *l = p->leaves;
    const uint8_t leaf = (uint8_t)l->count++;
    for (uint32_t box = 0; box < TIT_BOXES; ++box) {
        const uint32_t left = box >> KIND_BITS & (LEVELS - 1U);
        const uint32_t up = box >> KIND_BITS >> 3U;
        if ((box & (TIT_BOX_KINDS - 1U) & ~b->open_bits) == b->known && left >= b->left[0] && left < b->left[1] &&
            up >= b->up[0] && up < b->up[1]) {
            l->leaf_of[box] = leaf;
        }
    }
    uint32_t total = 0;
    for (uint32_t i = 0; i < TOKENS; ++i) {
        total += t->counts[i];
    }
    l->bits += t->cost;
    l->counted += total;
    const float log_total = tit_log2(total + 1U);
    for (uint32_t i = 0; i < TIT_FIRST_LENGTH; ++i) {
        const uint32_t uses = t->counts[(i < TOKENS) ? i : TOKENS - 1U];
        const float bits = log_total - ((uses > 0U) ? tit_log2(uses) : 0.0F) + (float)extra_bits(i);
        l->costs[leaf][i] = (uint16_t)(bits * (float)TIT_COST_BIT);
    }
    l->predictors[leaf] = guess_predictors[t->guess];
    return (uint16_t)tit_add_leaf(p->tree, guess_predictors[t->guess], 0, (uint8_t)(p->context + leaf));
}

/* Adds a branch to the tree, frees it and returns its root. */
static uint16_t plant(const planter *p, const twig *t) {
    static const tit_property properties[KIND_BITS] = {TIT_LEFT_SLOPE, TIT_UP_SLOPE, TIT_RIGHT_SLOPE};
    if (t->halves == NULL) {
        return add_leaf(p, t);
    }
    tit_node *nodes = p->tree->nodes;
    uint32_t root;
    if (t->split.question < KIND_BITS) { /* unlike neighbours differ upwards or downwards */
        root = tit_add_question(p->tree, properties[t->split.question], 0);
        const uint32_t less = tit_add_question(p->tree, properties[t->split.question], -1);
        const uint16_t unlike = plant(p, &t->halves[0]);
        const uint16_t alike = plant(p, &t->halves[1]);
        nodes[root].data.question.above = unlike;
        nodes[root].data.question.below = (uint16_t)less;
        nodes[less].data.question.above = alike;
        nodes[less].data.question.below = unlike;
    } else {
        const tit_property property = (t->split.question == KIND_BITS) ? TIT_LEFT : TIT_UP;
        root = tit_add_question(p->tree, property, tit_level_limits[t->split.level - 1U]);
        const uint16_t above = plant(p, &t->halves[1]);
        const uint16_t below = plant(p, &t->halves[0]);
        nodes[root].data.question.above = above;
        nodes[root].data.question.below = below;
    }
    tit_drop(t->halves);
    return (uint16_t)root;
}

enum { BOXES_AT_ONCE = 64 };

static void join_sums(void *context, uint32_t worker, uint32_t index) {
    grower *g = context;
    uint32_t used = 0;
    (void)worker;
    for (uint32_t box = index * BOXES_AT_ONCE; box < (index + 1U) * BOXES_AT_ONCE; ++box) {
        tit_guess_counts *sum = &g->sums->boxes[box];
        for (uint32_t i = 1; i < g->sum_count; ++i) {
            if (!is_empty(&g->sums[i].boxes[box], TOKENS)) {
                add_counts(sum, &g->sums[i].boxes[box], TOKENS);
            }
        }
        g->is_empty[box] = is_empty(sum, TOKENS);
        for (uint32_t t = 0; !g->is_empty[box] && t < TOKENS; ++t) {
            used |= (uint32_t)((sum->of[0][t] | sum->of[1][t] | sum->of[2][t]) != 0U) << (t / LANES);
        }
    }
    atomic_fetch_or(&g->used, used);
}

bool tit_grow_drawing_tree(tit_tree *tree, tit_drawing_leaves *leaves, uint16_t *root, tit_pool *pool,
                           tit_box_sums *sums, uint32_t sum_count, uint32_t context, uint32_t most) {
    grower g = {.pool = pool, .sums = sums, .sum_count = sum_count};
    tit_pool_run(pool, TIT_BOXES / BOXES_AT_ONCE, join_sums, &g);
    const uint32_t used = atomic_load(&g.used);
    g.tokens = (used == 0U) ? LANES : (32U - (uint32_t)__builtin_clz(used)) * LANES;
    twig all = {
        .branch = {.open_bits = TIT_BOX_KINDS - 1U, .left = {0U, LEVELS}, .up = {0U, LEVELS}},
        .room = TIT_DRAWING_LEAVES,
    };
    plan_twig(&g, &all);
    if (!atomic_load(&g.failed) && count_written(&all) > most) {
        drop_halves(&all);
        all.room = most / TIT_DRAWING_REPEATS;
        plan_twig(&g, &all);
    }
    if (atomic_load(&g.failed)) {
        return false;
    }
    const planter p = {.tree = tree, .leaves = leaves, .context = context};
    *root = plant(&p, &all);
    return true;
}
