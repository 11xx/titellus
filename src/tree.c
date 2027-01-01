#include "tree.h"

#include "memory.h"

enum {
    TOKENS = 48,
    NODE_NUMBERS = 5,
    NUMBER_CONTEXTS = 6,
    NUMBER_CODES = 4,
    SHORT_MAP_CODES = 8,
    MAX_DEPTH = 64, /* that the level of plain files allows */
};

static_assert((int)TOKENS <= (int)TIT_TREE_SYMBOLS, "working memory for a tree is enough");

static const tit_uint_config number_config = {.split = 4, .msb = 1, .lsb = 0};

uint32_t tit_add_question(tit_tree *tree, tit_property property, int32_t threshold) {
    assert(tree->count < TIT_TREE_NODES);
    tree->nodes[tree->count] = (tit_node){.property = property, .data.question = {.threshold = threshold}};
    return tree->count++;
}

uint32_t tit_add_leaf(tit_tree *tree, tit_predictor predictor, int32_t offset, uint8_t code) {
    assert(tree->count < TIT_TREE_NODES);
    tree->nodes[tree->count] = (tit_node){
        .property = TIT_LEAF,
        .data.leaf = {.predictor = predictor, .offset = offset, .code = code},
    };
    return tree->count++;
}

/* Whether two parts of a tree ask the same questions and end at the very same leaves. */
static bool is_same(const tit_tree *tree, uint32_t a, uint32_t b) {
    const tit_node *left = &tree->nodes[a];
    const tit_node *right = &tree->nodes[b];
    return a == b || (left->property != TIT_LEAF && left->property == right->property &&
                      left->data.question.threshold == right->data.question.threshold &&
                      is_same(tree, left->data.question.above, right->data.question.above) &&
                      is_same(tree, left->data.question.below, right->data.question.below));
}

uint32_t tit_ask(tit_tree *tree, tit_property property, int32_t threshold, uint32_t below, uint32_t above) {
    if (is_same(tree, below, above)) {
        return below;
    }
    const uint32_t node = tit_add_question(tree, property, threshold);
    tree->nodes[node].data.question.above = (uint16_t)above;
    tree->nodes[node].data.question.below = (uint16_t)below;
    return node;
}

/* A list of numbers, each in one of a few codes. */
typedef struct numbers {
    const uint32_t *values;
    const uint8_t *codes; /* for each value, or null when there is one */
    uint32_t count;
    uint32_t code_count;
} numbers;

/* Appends the codes, which come behind the choice of the kind of code, and then the numbers. */
static bool put_numbers(tit_bits *w, const numbers *n, tit_code_scratch *scratch) {
    uint32_t freq[NUMBER_CODES][TOKENS] = {{0}};
    tit_prefix_code codes[NUMBER_CODES][TOKENS];
    for (uint32_t i = 0; i < n->count; ++i) {
        freq[(n->codes != NULL) ? n->codes[i] : 0U][tit_tokenize(number_config, n->values[i]).token] += 1U;
    }
    for (uint32_t k = 0; k < n->code_count; ++k) {
        if (!tit_put_uint_config(w, number_config, TIT_MAX_CODE_BITS)) {
            return false;
        }
    }
    for (uint32_t k = 0; k < n->code_count; ++k) {
        tit_build_code(freq[k], TOKENS, codes[k], scratch);
        if (!tit_put_alphabet_size(w, tit_alphabet_size(freq[k], TOKENS))) {
            return false;
        }
    }
    for (uint32_t k = 0; k < n->code_count; ++k) {
        if (!tit_put_code(w, freq[k], codes[k], tit_alphabet_size(freq[k], TOKENS), scratch)) {
            return false;
        }
    }
    if (!tit_bits_reserve(w, (size_t)n->count * 5U)) {
        return false;
    }
    for (uint32_t i = 0; i < n->count; ++i) {
        const tit_token t = tit_tokenize(number_config, n->values[i]);
        const tit_prefix_code code = codes[(n->codes != NULL) ? n->codes[i] : 0U][t.token];
        tit_put(w, code.bits | (uint64_t)t.extra << code.len, code.len + t.extra_bits);
    }
    return true;
}

/* The numbers of a tree in the order in which they are written, with room for as many nodes as are. */
typedef struct tree_numbers {
    uint32_t *values;
    uint8_t *codes;
    uint16_t *queue;
    uint8_t *depth; /* of each in the queue below the root */
    uint32_t count;
} tree_numbers;

/* How many nodes a part of a tree has as it is written. */
static uint32_t count_nodes(const tit_tree *tree, uint32_t node) {
    const tit_node *n = &tree->nodes[node];
    return (n->property == TIT_LEAF)
               ? 1U
               : 1U + count_nodes(tree, n->data.question.below) + count_nodes(tree, n->data.question.above);
}

static bool open_numbers(tree_numbers *n, uint32_t nodes) {
    const size_t most = (size_t)nodes * NODE_NUMBERS;
    *n = (tree_numbers){
        .values = tit_new(most * sizeof *n->values),
        .codes = tit_new(most),
        .queue = tit_new(nodes * sizeof *n->queue),
        .depth = tit_new(nodes),
    };
    return n->values != NULL && n->codes != NULL && n->queue != NULL && n->depth != NULL;
}

static void close_numbers(const tree_numbers *n) {
    tit_drop(n->values);
    tit_drop(n->codes);
    tit_drop(n->queue);
    tit_drop(n->depth);
}

/* The format's contexts: threshold, property, predictor, offset and the two parts of a factor. */
static const uint8_t number_codes[NUMBER_CONTEXTS] = {0, 1, 2, 3, 2, 2};

static void add_number(tree_numbers *n, uint32_t context, uint32_t value) {
    n->codes[n->count] = number_codes[context];
    n->values[n->count++] = value;
}

/* Lists the nodes row by row from the root. */
static uint32_t list_nodes(tree_numbers *n, const tit_tree *tree, uint8_t *map) {
    uint32_t queued = 1;
    uint32_t leaves = 0;
    n->count = 0;
    n->queue[0] = 0;
    n->depth[0] = 0;
    for (uint32_t i = 0; i < queued; ++i) {
        const tit_node *node = &tree->nodes[n->queue[i]];
        if (node->property != TIT_LEAF) {
            add_number(n, 1U, (uint32_t)node->property + 1U);
            add_number(n, 0U, tit_pack_signed(node->data.question.threshold));
            assert(n->depth[i] < MAX_DEPTH);
            n->depth[queued] = n->depth[i] + 1U;
            n->depth[queued + 1U] = n->depth[i] + 1U;
            n->queue[queued++] = node->data.question.above;
            n->queue[queued++] = node->data.question.below;
            continue;
        }
        add_number(n, 1U, 0U);
        add_number(n, 2U, (uint32_t)node->data.leaf.predictor);
        add_number(n, 3U, tit_pack_signed(node->data.leaf.offset));
        add_number(n, 4U, 0U); /* not multiplied */
        add_number(n, 5U, 0U);
        map[leaves++] = node->data.leaf.code;
    }
    return leaves;
}

bool tit_put_tree(tit_bits *w, const tit_tree *tree, uint8_t *map, uint32_t *leaves, tit_code_scratch *scratch) {
    const uint32_t nodes = count_nodes(tree, 0U);
    tree_numbers n;
    assert(nodes < 2U * TIT_TREE_LEAVES);
    if (!open_numbers(&n, nodes) || !tit_bits_reserve(w, 32U)) {
        close_numbers(&n);
        return false;
    }
    *leaves = list_nodes(&n, tree, map);
    tit_put(w, 0U, 1U); /* no copies */
    tit_put(w, 1U | 2U << 1U, 3U); /* the code of each context in two bits */
    for (uint32_t i = 0; i < NUMBER_CONTEXTS; ++i) {
        tit_put(w, number_codes[i], 2U);
    }
    tit_put(w, 1U, 1U); /* prefix codes */
    const numbers list = {.values = n.values, .codes = n.codes, .count = n.count, .code_count = NUMBER_CODES};
    const bool ok = put_numbers(w, &list, scratch);
    close_numbers(&n);
    return ok;
}

bool tit_put_context_map(tit_bits *w, const uint8_t *map, uint32_t contexts, tit_code_scratch *scratch) {
    uint32_t codes = 0;
    for (uint32_t i = 0; i < contexts; ++i) {
        codes = (map[i] >= codes) ? map[i] + 1U : codes;
    }
    if (!tit_bits_reserve(w, 16U + (size_t)contexts)) {
        return false;
    }
    if (codes <= SHORT_MAP_CODES) {
        uint32_t width = (codes <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(codes - 1U);
        tit_put(w, 1U | width << 1U, 3U);
        for (uint32_t i = 0; i < contexts; ++i) {
            tit_put(w, map[i], width);
        }
        return true;
    }
    uint32_t *values = tit_new(contexts * sizeof *values);
    if (values == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < contexts; ++i) {
        values[i] = map[i];
    }
    tit_put(w, 0U, 3U); /* a coded list, as it is, without copies */
    tit_put(w, 1U, 1U); /* a prefix code */
    const bool ok = put_numbers(w, &(numbers){.values = values, .count = contexts, .code_count = 1U}, scratch);
    tit_drop(values);
    return ok;
}
