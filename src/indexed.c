#include "indexed.h"

#include <stdatomic.h>

#include "logarithm.h"
#include "memory.h"
#include "palette.h"

/* One question about a pixel's neighbours for each bit of its kind. */
enum {
    QUESTIONS = 5,
    LEAF_BITS = 10, /* of a leaf and of a question in the coded tree, about */
    QUESTION_BITS = 14,
    UNSEEN_BITS = 14, /* of a token that a code does not have yet */
    UNKNOWN = UINT8_MAX,
    PALETTE_LEAVES = 9, /* at most, for the rows of the palette */
    MOST_LEAVES = 243, /* of a class: each question leads to three subtrees */
    MOST_USES = 1 +
        3 * (TIT_MAX_CLASSES - 1), /* of classes: a change parts the groups above, its own and those below */
};

/* For a set of kinds that agree in some bits and are free in others, the cheapest tree and the leaf for all of them. */
typedef struct plan {
    float cost; /* in bits, of the numbers and of the tree; negative while it is not known */
    uint8_t question; /* or QUESTIONS for a leaf */
    uint8_t code; /* of the leaf */
    float tree_bits; /* the part of the cost that is the tree's own */
} plan;

typedef struct tree_builder {
    tit_tree tree;
    const tit_indexed *x;
    tit_codes *codes;
    float token_bits[TIT_MAX_CONTEXTS][TIT_TOKENS]; /* for each code */
    uint32_t uses[TIT_MAX_CLASSES]; /* how often the tree of a class is written */
    struct class_planner *planners;
} tree_builder;

/* What the tree of one class is planned with. */
typedef struct class_planner {
    const tree_builder *b;
    uint32_t pixel_class;
    uint32_t used; /* a bit for each kind that occurs in the class */
    float kind_bits[TIT_PIXEL_KINDS][TIT_MAX_CONTEXTS]; /* what the numbers of a kind take in each code */
    plan plans[TIT_PIXEL_KINDS][TIT_PIXEL_KINDS]; /* by the known bits and the free ones */
} class_planner;

typedef struct section_work {
    const tit_indexed *x;
    const tit_codes *codes;
    tit_bits *sections;
    uint32_t count;
    uint32_t at_once;
    _Atomic bool failed;
} section_work;

/* What so many bits in the tree of a class cost. */
static float tree_cost(const class_planner *k, uint32_t bits) {
    return (float)(bits * k->b->uses[k->pixel_class]);
}

static bool is_two_sided(const class_planner *k, uint32_t question) {
    return question < 3U || k->b->x->starts[k->pixel_class] > 0U;
}

/* The predictor of all kinds of a set that occur, or UNKNOWN when they differ. */
static uint8_t common_predictor(const class_planner *k, uint32_t known, uint32_t open_bits) {
    const uint8_t *predictors = k->b->x->predictors + (size_t)k->pixel_class * TIT_PIXEL_KINDS;
    uint8_t common = UNKNOWN;
    for (uint32_t more = open_bits;; more = (more - 1U) & open_bits) {
        const uint32_t kind = known | more;
        if ((k->used >> kind & 1U) != 0U) {
            if (common != UNKNOWN && common != predictors[kind]) {
                return UNKNOWN;
            }
            common = predictors[kind];
        }
        if (more == 0U) {
            return (common == UNKNOWN) ? predictors[known] : common;
        }
    }
}

static void plan_leaf(class_planner *k, uint32_t known, uint32_t open_bits, plan *p) {
    const uint8_t distances =
        k->b->codes->map[tit_indexed_distances(k->b->x->classes)]; /* split into tokens in another way */
    for (uint32_t code = 0; code < k->b->codes->count; ++code) {
        if (code == distances) {
            continue;
        }
        float bits = 0.0F;
        for (uint32_t more = open_bits;; more = (more - 1U) & open_bits) {
            bits += k->kind_bits[known | more][code];
            if (more == 0U) {
                break;
            }
        }
        bits += tree_cost(k, LEAF_BITS);
        if (p->cost < 0.0F || bits < p->cost) {
            *p = (plan){.cost = bits, .question = QUESTIONS, .code = (uint8_t)code};
        }
    }
}

static float plan_tree(class_planner *k, uint32_t known, uint32_t open_bits) {
    plan *p = &k->plans[known][open_bits];
    if (p->cost >= 0.0F) {
        return p->cost;
    }
    if (common_predictor(k, known, open_bits) != UNKNOWN) {
        plan_leaf(k, known, open_bits, p);
    }
    for (uint32_t q = 0; q < QUESTIONS; ++q) {
        const uint32_t bit = 1U << q;
        if ((open_bits & bit) == 0U) {
            continue;
        }
        const float unlike = plan_tree(k, known, open_bits & ~bit);
        const float same = plan_tree(k, known | bit, open_bits & ~bit);
        float cost = unlike + same + tree_cost(k, QUESTION_BITS);
        if (is_two_sided(k, q)) { /* unlike neighbours differ upwards or downwards, so their tree is written twice */
            cost += k->plans[known][open_bits & ~bit].tree_bits + tree_cost(k, QUESTION_BITS);
        }
        if (p->cost < 0.0F || cost < p->cost) {
            *p = (plan){.cost = cost, .question = (uint8_t)q};
        }
    }
    p->tree_bits = 0.0F;
    if (p->question == QUESTIONS) {
        p->tree_bits = tree_cost(k, LEAF_BITS);
    } else {
        const uint32_t bit = 1U << p->question;
        const float sides = is_two_sided(k, p->question) ? 2.0F : 1.0F;
        p->tree_bits = sides * (k->plans[known][open_bits & ~bit].tree_bits + tree_cost(k, QUESTION_BITS)) +
                       k->plans[known | bit][open_bits & ~bit].tree_bits;
    }
    return p->cost;
}

/* The leaves of a class as its tree is written, where what two questions lead to is repeated. */
static uint32_t count_leaves(const class_planner *k, uint32_t known, uint32_t open_bits) {
    const uint32_t question = k->plans[known][open_bits].question;
    if (question == QUESTIONS) {
        return 1U;
    }
    const uint32_t rest = open_bits & ~(1U << question);
    return count_leaves(k, known, rest) * (is_two_sided(k, question) ? 2U : 1U) +
           count_leaves(k, known | 1U << question, rest);
}

static uint16_t build(tree_builder *b, const class_planner *k, uint32_t known, uint32_t open_bits) {
    static const tit_property properties[QUESTIONS] = {TIT_LEFT_SLOPE, TIT_UP_SLOPE, TIT_RIGHT_SLOPE, TIT_LEFT, TIT_UP};
    const uint32_t first = k->pixel_class * TIT_PIXEL_KINDS;
    const int32_t ground = (int32_t)k->b->x->starts[k->pixel_class];
    const plan p = k->plans[known][open_bits];
    if (p.question == QUESTIONS) {
        const uint8_t predictor = common_predictor(k, known, open_bits);
        for (uint32_t more = open_bits;; more = (more - 1U) & open_bits) {
            k->b->codes->map[TIT_PALETTE_CONTEXTS + first + (known | more)] = p.code;
            if (more == 0U) {
                break;
            }
        }
        return (uint16_t)tit_add_leaf(&b->tree, predictor, (predictor == TIT_PREDICT_ZERO) ? ground : 0,
                                      (uint8_t)(TIT_PALETTE_CONTEXTS + first + known));
    }
    const uint32_t rest = open_bits & ~(1U << p.question);
    const tit_property property = properties[p.question];
    const int32_t even = (property == TIT_LEFT || property == TIT_UP) ? ground : 0;
    const uint32_t root = tit_add_question(&b->tree, property, even);
    const uint16_t unlike = build(b, k, known, rest);
    const uint16_t same = build(b, k, known | 1U << p.question, rest);
    b->tree.nodes[root].data.question.above = unlike;
    b->tree.nodes[root].data.question.below = same;
    if (is_two_sided(k, p.question)) {
        const uint32_t second = tit_add_question(&b->tree, property, even - 1);
        b->tree.nodes[second].data.question.above = same;
        b->tree.nodes[second].data.question.below = unlike;
        b->tree.nodes[root].data.question.below = (uint16_t)second;
    }
    return (uint16_t)root;
}

/* What each token takes in each code, as the contexts are shared out so far. */
static void price_tokens(tree_builder *b) {
    const uint32_t contexts = tit_indexed_contexts(b->x->classes);
    for (uint32_t code = 0; code < b->codes->count; ++code) {
        uint32_t sum[TIT_TOKENS] = {0};
        uint32_t total = 1;
        for (uint32_t c = 0; c < contexts; ++c) {
            for (uint32_t t = 0; b->codes->map[c] == code && t < TIT_TOKENS; ++t) {
                sum[t] += b->x->counts->of[c][t];
                total += b->x->counts->of[c][t];
            }
        }
        const float log_total = tit_log2(total);
        for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
            b->token_bits[code][t] = (sum[t] > 0U) ? log_total - tit_log2(sum[t]) : (float)UNSEEN_BITS;
        }
    }
}

static void plan_class(void *context, uint32_t worker, uint32_t index) {
    class_planner *k = (class_planner *)context + index;
    (void)worker;
    const tree_builder *b = k->b;
    const uint32_t first = TIT_PALETTE_CONTEXTS + index * TIT_PIXEL_KINDS;
    k->pixel_class = index;
    k->used = (b->x->copied != NULL) ? b->x->copied[index] : 0U; /* what is copied is added to a guess all the same */
    memset(k->kind_bits, 0, sizeof k->kind_bits);
    for (uint32_t kind = 0; kind < TIT_PIXEL_KINDS; ++kind) {
        const uint32_t *counts = b->x->counts->of[first + kind];
        for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
            if (counts[t] == 0U) {
                continue;
            }
            k->used |= 1U << kind;
            for (uint32_t code = 0; code < b->codes->count; ++code) {
                k->kind_bits[kind][code] += (float)counts[t] * b->token_bits[code][t];
            }
        }
        for (uint32_t open_bits = 0; open_bits < TIT_PIXEL_KINDS; ++open_bits) {
            k->plans[kind][open_bits].cost = -1.0F;
        }
    }
    (void)plan_tree(k, 0U, TIT_PIXEL_KINDS - 1U);
}

/* Leaves out the codes that no context has any more. */
static void renumber_codes(tree_builder *b) {
    const uint32_t contexts = tit_indexed_contexts(b->x->classes);
    b->codes->map[1] = b->codes->map[0]; /* the first row of the palette has one leaf */
    uint8_t numbers[TIT_MAX_CONTEXTS];
    uint32_t count = 0;
    for (uint32_t code = 0; code < b->codes->count; ++code) {
        bool occurs = false;
        for (uint32_t c = 0; c < contexts; ++c) {
            occurs = occurs || b->codes->map[c] == code;
        }
        numbers[code] = (uint8_t)count;
        count += occurs ? 1U : 0U;
    }
    for (uint32_t c = 0; c < contexts; ++c) {
        b->codes->map[c] = numbers[b->codes->map[c]];
    }
    b->codes->count = count;
}

/* The subtree for the rows from first to before last, counted over all groups; classes holds those of the classes. */
static uint16_t find_class(tree_builder *b, uint32_t first, uint32_t last, const uint16_t *classes) {
    const tit_stretch *stretches = b->x->stretches;
    const uint32_t dim = b->x->frame.group_dim;
    const uint32_t columns = (b->x->frame.width + dim - 1U) / dim; /* of groups */
    uint32_t i = 0;
    while (stretches[i].end <= first) {
        i += 1U;
    }
    if (stretches[i].end >= last) {
        b->uses[stretches[i].pixel_class] += 1U;
        return classes[stretches[i].pixel_class];
    }
    uint32_t middle = stretches[i].end;
    uint32_t root = 0;
    if (first / dim != (last - 1U) / dim) { /* between groups, which are streams of their own, next to the change */
        middle = (middle / dim > first / dim) ? middle / dim * dim : (first / dim + 1U) * dim;
        root =
            tit_add_question(&b->tree, TIT_STREAM, (int32_t)tit_frame_stream(&b->x->frame, middle / dim * columns) - 1);
    } else {
        root = tit_add_question(&b->tree, TIT_ROW, (int32_t)(middle % dim) - 1);
    }
    const uint16_t above = find_class(b, middle, last, classes);
    const uint16_t below = find_class(b, first, middle, classes);
    b->tree.nodes[root].data.question.above = above;
    b->tree.nodes[root].data.question.below = below;
    return (uint16_t)root;
}

/*
 * Plans the trees of all classes. False when readers might not take as many leaves, which are counted a little high.
 * Tiny frames of many classes can come to that.
 */
static bool plan_classes(tree_builder *b, tit_pool *pool) {
    static_assert(MOST_USES * MOST_LEAVES + PALETTE_LEAVES <= TIT_TREE_LEAVES, "every tree can be written");
    for (uint32_t c = 0; c < b->x->classes; ++c) {
        b->planners[c].b = b;
    }
    tit_pool_run(pool, b->x->classes, plan_class, b->planners);
    uint64_t leaves = PALETTE_LEAVES;
    for (uint32_t c = 0; c < b->x->classes; ++c) {
        leaves += (uint64_t)count_leaves(&b->planners[c], 0U, TIT_PIXEL_KINDS - 1U) * b->uses[c];
    }
    const uint64_t samples = (uint64_t)b->x->frame.width * b->x->frame.height * b->x->channels;
    return 2U * leaves <= TIT_TREE_FREE_NODES + samples / TIT_TREE_NODE_SAMPLES;
}

/*
 * The palette is told from the pixels by its stream, or by its channel where all is in one stream. False when readers
 * would not take the tree.
 */
static bool build_tree(tree_builder *b, tit_pool *pool, bool one_group) {
    const uint32_t root = tit_add_question(&b->tree, one_group ? TIT_CHANNEL : TIT_STREAM, 0);
    uint16_t classes[TIT_MAX_CLASSES] = {0};
    const uint32_t nodes = b->tree.count;
    memset(b->uses, 0, sizeof b->uses);
    b->uses[0] = 1;
    if (b->x->classes > 1U) {
        b->uses[0] = 0;
        (void)find_class(b, 0, b->x->frame.height, classes); /* only to count the uses */
        b->tree.count = nodes;
    }
    price_tokens(b);
    if (!plan_classes(b, pool)) {
        return false;
    }
    for (uint32_t c = 0; c < b->x->classes; ++c) {
        classes[c] = build(b, &b->planners[c], 0U, TIT_PIXEL_KINDS - 1U);
    }
    renumber_codes(b);
    const uint16_t pixels = (b->x->classes > 1U) ? find_class(b, 0, b->x->frame.height, classes) : classes[0];
    b->tree.nodes[root].data.question.above = pixels;
    b->tree.nodes[root].data.question.below = tit_add_palette_leaves(&b->tree);
    return true;
}

/* The part that all groups share, and the group itself where there is one. */
static bool put_shared(tit_indexed_code *code, tit_pool *pool, const tit_indexed *x, tit_codes *codes,
                       tit_symbols *palette) {
    const bool one_group = code->count == 1U;
    tit_bits *out = &code->front;
    const uint32_t contexts = tit_indexed_contexts(x->classes);
    tree_builder *b = tit_new(sizeof *b);
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    class_planner *planners = tit_new(x->classes * sizeof *planners);
    bool ok = b != NULL && scratch != NULL && planners != NULL && tit_bits_reserve(out, 64U) &&
              tit_group_contexts(codes, x->counts, contexts, true);
    if (ok) {
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        b->tree.count = 0;
        b->x = x;
        b->codes = codes;
        b->planners = planners;
        code->fits = build_tree(b, pool, one_group);
    }
    if (ok && code->fits) {
        uint8_t map[TIT_TREE_LEAVES + 1];
        uint32_t leaves = 0;
        ok = tit_put_tree(out, &b->tree, map, &leaves, scratch);
        for (uint32_t i = 0; i < leaves; ++i) {
            map[i] = codes->map[map[i]];
        }
        map[leaves] = codes->map[tit_indexed_distances(x->classes)];
        const tit_stream_kind kind = {
            .map = map,
            .contexts = leaves + 1U,
            .has_copies = true,
            .config = tit_indexed_config,
        };
        ok = ok && tit_put_codes(out, pool, codes, x->counts, contexts, &kind, scratch) && tit_bits_reserve(out, 64U);
    }
    if (ok && code->fits) {
        tit_put_palette_header(out, x->colours, x->channels);
        if (one_group && x->groups[0].count > 0U) {
            ok = tit_symbols_reserve(palette, x->groups[0].count);
            if (ok) {
                memcpy(palette->items + palette->count, x->groups[0].items, x->groups[0].count * sizeof(tit_symbol));
                palette->count += x->groups[0].count;
            }
        }
        ok = ok && tit_put_symbols(out, codes, palette);
    }
    tit_drop(b);
    tit_drop(planners);
    tit_drop(scratch);
    return ok;
}

/* Writes some groups at once, whose streams take turns. */
static void put_groups(void *context, uint32_t worker, uint32_t index) {
    section_work *w = context;
    (void)worker;
    const uint32_t first = index * w->at_once;
    const uint32_t count = (w->count - first < w->at_once) ? w->count - first : w->at_once;
    tit_bits *out[TIT_STREAMS_AT_ONCE] = {NULL};
    const tit_symbols *symbols[TIT_STREAMS_AT_ONCE] = {NULL};
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = &w->sections[first + i];
        symbols[i] = &w->x->groups[first + i];
        if (!tit_bits_reserve(out[i], 16U)) {
            atomic_store(&w->failed, true);
            return;
        }
        tit_put(out[i], 1U | 1U << 1U, 4U); /* the shared tree, default weights, no transform */
    }
    if (!tit_put_streams(out, w->codes, symbols, count)) {
        atomic_store(&w->failed, true);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        tit_align(out[i]);
    }
}

bool tit_code_indexed(tit_indexed_code *code, tit_pool *pool, const tit_indexed *x) {
    const uint32_t count = tit_frame_group_count(&x->frame);
    tit_symbols palette = {.counts = x->counts};
    tit_codes codes = {0};
    *code = (tit_indexed_code){
        .frame = x->frame,
        .count = count,
        .sections = tit_new_zeroed(count, sizeof *code->sections),
        .fits = x->colours <= TIT_MAX_PALETTE,
        .is_wide = x->colours > TIT_NARROW_PALETTE,
    };
    section_work work = {.x = x, .codes = &codes, .sections = code->sections, .count = count};
    bool ok =
        work.sections != NULL && (!code->fits || (tit_push_palette(&palette, x->palette, x->colours, x->channels) &&
                                                  put_shared(code, pool, x, &codes, &palette)));
    if (ok && code->fits && count > 1U) {
        work.at_once = tit_streams_at_once(count, tit_pool_threads(pool));
        tit_pool_run(pool, (count + work.at_once - 1U) / work.at_once, put_groups, &work);
        ok = !atomic_load(&work.failed);
    }
    if (!code->fits) {
        tit_drop(code->front.data);
        tit_drop(code->sections);
        code->front = (tit_bits){0};
        code->sections = NULL;
    }
    tit_drop(palette.items);
    tit_free_codes(&codes);
    return ok;
}

bool tit_add_indexed(tit_file *file, const tit_indexed_code *code, const tit_bits *patches) {
    tit_section *list = tit_new(code->count * sizeof *list);
    tit_bits front = {0};
    if (list == NULL || (patches != NULL && !tit_put_bits(&front, patches)) || !tit_put_bits(&front, &code->front)) {
        return false;
    }
    tit_align(&front);
    tit_frame frame = code->frame;
    frame.has_patches = patches != NULL;
    frame.shared = (tit_section){front.data, front.len};
    frame.groups = list;
    list[0] = frame.shared;
    for (uint32_t i = 0; code->count > 1U && i < code->count; ++i) {
        list[i] = (tit_section){code->sections[i].data, code->sections[i].len};
    }
    return tit_add_frame(file, &frame);
}
