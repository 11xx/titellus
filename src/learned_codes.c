#include "learned_codes.h"

#include <string.h>

#include "memory.h"

static const tit_uint_config configs[TIT_TOKEN_WAYS] = {
    {0U, 0U, 0U}, {2U, 0U, 0U}, {3U, 1U, 0U}, {4U, 1U, 0U}, {4U, 2U, 0U}, {4U, 1U, 2U}, {5U, 2U, 0U}, {7U, 0U, 0U},
};
enum {
    MOST_CODES = TIT_MAX_CONTEXTS,
};

/* The way in which numbers are priced while it is open which leaves share a code. */
static const tit_uint_config price_config = {.split = 4, .msb = 1, .lsb = 0};

/* A number of a kind. */
static uint32_t example_of(uint32_t kind) {
    if (kind < TIT_EXACT_KINDS) {
        return kind;
    }
    const uint32_t rest = kind - TIT_EXACT_KINDS;
    const uint32_t length = 8U + (rest >> 4U);
    return 1U << length | (rest >> 2U & 3U) << (length - 2U) | (rest & 3U);
}

static tit_symbol symbol_of(tit_token t) {
    return (tit_symbol){.extra = t.extra, .tag = t.extra_bits | t.token << TIT_TOKEN_SHIFT};
}

/* Chooses a config for each code from how often each kind of number comes in it. */
static bool choose_configs(tit_learned_codes *c, tit_kind_counts *kinds) {
    float least[TIT_MAX_CONTEXTS];
    tit_counts *counts = tit_new(sizeof *counts);
    for (uint32_t i = 0; counts != NULL && i < TIT_TOKEN_WAYS; ++i) {
        uint64_t extra[TIT_MAX_CONTEXTS] = {0};
        memset(counts, 0, c->codes.count * sizeof counts->of[0]);
        for (uint32_t kind = 0; kind < TIT_NUMBER_KINDS; ++kind) {
            const tit_token t = tit_tokenize(configs[i], example_of(kind));
            if (kind < TIT_EXACT_KINDS) {
                c->symbols[i][kind] = symbol_of(t);
            }
            for (uint32_t code = 0; code < c->codes.count; ++code) {
                counts->of[code][t.token] += kinds[code][kind];
                extra[code] += (uint64_t)kinds[code][kind] * t.extra_bits;
            }
        }
        for (uint32_t code = 0; code < c->codes.count; ++code) {
            const float bits = tit_counts_cost(counts->of[code], TIT_TOKENS) + (float)extra[code];
            if (i == 0U || bits < least[code]) {
                least[code] = bits;
                c->configs[code] = configs[i];
                c->ways[code] = (uint8_t)i;
            }
        }
    }
    tit_drop(counts);
    return counts != NULL;
}

/* Shares out the leaves among codes. */
static bool share_codes(tit_learned_codes *c, tit_kind_counts *counts, uint32_t leaves) {
    uint32_t (*tokens)[TIT_TOKENS] = tit_new_zeroed(leaves, sizeof *tokens);
    for (uint32_t kind = 0; tokens != NULL && kind < TIT_NUMBER_KINDS; ++kind) {
        const uint32_t token = tit_tokenize(price_config, example_of(kind)).token;
        for (uint32_t i = 0; i < leaves; ++i) {
            tokens[i][token] += counts[i][kind];
        }
    }
    const bool ok = tokens != NULL && tit_share_codes((const uint32_t (*)[TIT_TOKENS])tokens, leaves, MOST_CODES,
                                                      c->code_of, &c->codes.count);
    tit_drop(tokens);
    return ok;
}

bool tit_learned_make_codes(tit_learned_codes *c, tit_kind_counts *counts, uint32_t leaves) {
    memset(c, 0, sizeof *c);
    if (!share_codes(c, counts, leaves)) {
        return false;
    }
    tit_kind_counts *sums = tit_new_zeroed(c->codes.count, sizeof *sums);
    for (uint32_t i = 0; sums != NULL && i < leaves; ++i) {
        for (uint32_t kind = 0; kind < TIT_NUMBER_KINDS; ++kind) {
            sums[c->code_of[i]][kind] += counts[i][kind];
        }
    }
    const bool ok = sums != NULL && choose_configs(c, sums);
    for (uint32_t code = 0; ok && code < c->codes.count; ++code) {
        c->codes.map[code] = (uint8_t)code;
        for (uint32_t kind = 0; kind < TIT_NUMBER_KINDS; ++kind) {
            if (sums[code][kind] > 0U) {
                c->counts.of[code][tit_tokenize(c->configs[code], example_of(kind)).token] += sums[code][kind];
            }
        }
    }
    tit_drop(sums);
    return ok;
}

void tit_learned_free_codes(tit_learned_codes *c) {
    if (c != NULL) {
        tit_free_codes(&c->codes);
    }
}

/* Puts the codes into the leaves under a node, and returns how many leaves there are before the next node. */
static uint32_t set_codes(tit_tree *tree, uint32_t node, const uint8_t *code_of, uint32_t leaf) {
    tit_node *n = &tree->nodes[node];
    if (n->property == TIT_LEAF) {
        n->data.leaf.code = code_of[leaf];
        return leaf + 1U;
    }
    return set_codes(tree, n->data.question.above, code_of, set_codes(tree, n->data.question.below, code_of, leaf));
}

bool tit_learned_put_front(tit_bits *out, tit_pool *pool, tit_learned_tree *tree, uint32_t parts,
                           tit_learned_codes *c) {
    tit_code_scratch *scratch = tit_new_code_scratch(TIT_TREE_SYMBOLS);
    uint8_t *map = tit_new(TIT_TREE_LEAVES + 1U);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && map != NULL && tit_bits_reserve(out, 64U);
    for (uint32_t p = 0; p < parts; ++p) {
        (void)set_codes(&tree->tree, tree->roots[p], c->code_of, tree->first[p]);
    }
    if (ok) {
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, &tree->tree, map, &leaves, scratch);
    }
    const tit_stream_kind kind = {.map = map, .contexts = leaves, .configs = c->configs};
    ok = ok && tit_put_codes(out, pool, &c->codes, &c->counts, c->codes.count, &kind, scratch);
    tit_drop(map);
    tit_drop(scratch);
    return ok;
}

void tit_learned_list_symbols(const tit_learned_codes *c, uint32_t first_leaf, const uint8_t *leaves,
                              const uint16_t *numbers, size_t count, tit_symbol *symbols) {
    uint32_t codes[TIT_LEARNED_LEAVES];
    const tit_symbol *exact[TIT_LEARNED_LEAVES];
    for (uint32_t i = 0; i < TIT_LEARNED_LEAVES && first_leaf + i < TIT_ALL_LEAVES; ++i) {
        codes[i] = c->code_of[first_leaf + i];
        exact[i] = c->symbols[c->ways[codes[i]]];
    }
    for (size_t i = 0; i < count; ++i) {
        const uint32_t leaf = leaves[i];
        const uint32_t code = codes[leaf];
        tit_symbol s;
        if (numbers[i] < TIT_EXACT_KINDS) {
            s = exact[leaf][numbers[i]];
        } else {
            s = symbol_of(tit_tokenize(c->configs[code], numbers[i]));
        }
        s.tag |= code << TIT_CONTEXT_SHIFT;
        symbols[i] = s;
    }
}
