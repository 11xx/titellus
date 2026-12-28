#include "tree.h"

enum {
    TOKENS = 48,
    NODE_NUMBERS = 5,
    SHORT_MAP_CODES = 8,
};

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

/* A short list of numbers in one code of its own. */
static bool put_numbers(tit_bits *w, const uint32_t *values, uint32_t count, tit_code_scratch *scratch) {
    uint32_t freq[TOKENS] = {0};
    tit_prefix_code codes[TOKENS];
    for (uint32_t i = 0; i < count; ++i) {
        freq[tit_tokenize(number_config, values[i]).token] += 1U;
    }
    tit_build_code(freq, TOKENS, codes, scratch);
    uint32_t alphabet = tit_alphabet_size(freq, TOKENS);
    if (!tit_put_uint_config(w, number_config, TIT_MAX_CODE_BITS) || !tit_put_alphabet_size(w, alphabet) ||
        !tit_put_code(w, freq, codes, alphabet, scratch) || !tit_bits_reserve(w, (size_t)count * 5U)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        tit_token t = tit_tokenize(number_config, values[i]);
        tit_put(w, codes[t.token].bits | (uint64_t)t.extra << codes[t.token].len, codes[t.token].len + t.extra_bits);
    }
    return true;
}

bool tit_put_tree(tit_bits *w, const tit_tree *tree, uint8_t *map, uint32_t *leaves, tit_code_scratch *scratch) {
    uint32_t values[TIT_TREE_NODES * NODE_NUMBERS];
    uint16_t queue[TIT_TREE_NODES] = {0};
    uint32_t queued = 1;
    uint32_t n = 0;
    *leaves = 0;
    for (uint32_t i = 0; i < queued; ++i) {
        const tit_node *node = &tree->nodes[queue[i]];
        if (node->property != TIT_LEAF) {
            values[n++] = (uint32_t)node->property + 1U;
            values[n++] = tit_pack_signed(node->data.question.threshold);
            queue[queued++] = node->data.question.above;
            queue[queued++] = node->data.question.below;
            continue;
        }
        values[n++] = 0U;
        values[n++] = (uint32_t)node->data.leaf.predictor;
        values[n++] = tit_pack_signed(node->data.leaf.offset);
        values[n++] = 0U; /* not multiplied */
        values[n++] = 0U;
        map[(*leaves)++] = node->data.leaf.code;
    }
    if (!tit_bits_reserve(w, 16U)) {
        return false;
    }
    tit_put(w, 2U, 4U); /* no copies, one code for all kinds of number */
    tit_put(w, 1U, 1U); /* a prefix code */
    return put_numbers(w, values, n, scratch);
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
    uint32_t values[TIT_TREE_NODES];
    for (uint32_t i = 0; i < contexts; ++i) {
        values[i] = map[i];
    }
    tit_put(w, 0U, 3U); /* a coded list, as it is, without copies */
    tit_put(w, 1U, 1U); /* a prefix code */
    return put_numbers(w, values, contexts, scratch);
}
