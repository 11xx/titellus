#include "read_tree.h"

#include "read_quick.h"

enum {
    MAX_NODES = 1 << 22,
    MAX_HEIGHT = 2048,
    FIRST_NODES = 64,
};

/* What the numbers of a tree are about, each kind being a context of its own. */
enum {
    IN_THRESHOLD = 0,
    IN_PROPERTY,
    IN_PREDICTOR,
    IN_OFFSET,
    IN_SHIFT,
    IN_FACTOR,
    TREE_CONTEXTS,
};

static void note_node(tit_read_tree *tree, const tit_read_node *n) {
    if (n->property == TIT_READ_LEAF) {
        tree->predictors |= 1U << n->predictor;
    } else if (n->property < TIT_PLAIN_PROPERTIES) {
        tree->asked |= 1U << n->property;
    } else {
        const uint32_t back = (uint32_t)(n->property - TIT_PLAIN_PROPERTIES) / TIT_BEFORE_PROPERTIES + 1U;
        tree->earlier = (back > tree->earlier) ? back : tree->earlier;
    }
}

/* Nodes come level by level. waiting counts those that a question has promised and that are still to come. */
static titellus_status read_node(tit_symbols *symbols, tit_in *in, uint32_t index, uint32_t waiting, uint32_t *leaves,
                                 tit_read_node *node) {
    const uint32_t property = tit_symbols_read(symbols, IN_PROPERTY, in);
    if (property > TIT_PROPERTIES) {
        return tit_in_failed(in) ? TITELLUS_DAMAGED : TITELLUS_UNSUPPORTED;
    }
    if (property != 0U) {
        *node = (tit_read_node){
            .value = tit_unpack_signed(tit_symbols_read(symbols, IN_THRESHOLD, in)),
            .next = index + waiting + 1U,
            .property = (int16_t)(property - 1U),
        };
        return TITELLUS_OK;
    }
    const uint32_t predictor = tit_symbols_read(symbols, IN_PREDICTOR, in);
    const int32_t offset = tit_unpack_signed(tit_symbols_read(symbols, IN_OFFSET, in));
    const uint32_t shift = tit_symbols_read(symbols, IN_SHIFT, in);
    if (predictor >= TIT_PREDICTORS || shift > 30U) {
        return TITELLUS_DAMAGED;
    }
    const uint32_t factor = tit_symbols_read(symbols, IN_FACTOR, in);
    if (factor >= (1U << (31U - shift)) - 1U) {
        return TITELLUS_DAMAGED;
    }
    *node = (tit_read_node){
        .value = offset,
        .next = (*leaves)++,
        .multiplier = (factor + 1U) << shift,
        .property = TIT_READ_LEAF,
        .predictor = (uint8_t)predictor,
    };
    return TITELLUS_OK;
}

static titellus_status read_nodes(tit_guard *guard, tit_in *in, tit_symbols *symbols, uint64_t most,
                                  tit_read_tree *tree, uint32_t *leaves) {
    uint32_t capacity = 0;
    uint16_t *heights = NULL;
    titellus_status status = TITELLUS_OK;
    for (uint32_t waiting = 1; waiting > 0U; ++tree->count) {
        const uint32_t i = tree->count;
        if (i > most || tit_in_failed(in)) {
            status = TITELLUS_DAMAGED;
            break;
        }
        if (i + waiting + 2U > capacity) {
            capacity = (capacity == 0U) ? FIRST_NODES : (i + waiting + 2U) * 2U;
            uint16_t *grown_heights = tit_guard_grow(guard, heights, capacity, sizeof *heights);
            heights = (grown_heights != NULL) ? grown_heights : heights;
            tit_read_node *grown = tit_guard_grow(guard, tree->nodes, capacity, sizeof *grown);
            tree->nodes = (grown != NULL) ? grown : tree->nodes;
            if (grown_heights == NULL || grown == NULL || !tit_guard_spend(guard, capacity)) {
                status = tit_guard_status(guard);
                break;
            }
            heights[0] = (i == 0U) ? 0U : heights[0];
        }
        waiting -= 1U;
        tit_read_node *n = &tree->nodes[i];
        status = read_node(symbols, in, i, waiting, leaves, n);
        if (status != TITELLUS_OK) {
            break;
        }
        note_node(tree, n);
        if (n->property == TIT_READ_LEAF) {
            continue;
        }
        if (heights[i] >= MAX_HEIGHT) {
            status = TITELLUS_DAMAGED;
            break;
        }
        heights[n->next] = heights[n->next + 1U] = (uint16_t)(heights[i] + 1U);
        tree->height = (heights[i] >= tree->height) ? heights[i] + 1U : tree->height;
        waiting += 2U;
    }
    tit_guard_free(guard, heights);
    return status;
}

static titellus_status read_tree(tit_guard *guard, tit_in *in, uint64_t most, tit_read_tree *tree, uint32_t *leaves) {
    tit_codes codes;
    tit_symbols symbols;
    titellus_status status = tit_codes_read(guard, in, TREE_CONTEXTS, &codes);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!codes.copies && codes.lone[codes.map[IN_PROPERTY]] > 0) { /* a tree of questions alone never ends */
        tit_codes_close(guard, &codes);
        return TITELLUS_DAMAGED;
    }
    status = tit_symbols_open(guard, &codes, in, 0U, UINT64_MAX, false, &symbols);
    if (status == TITELLUS_OK) {
        status = read_nodes(guard, in, &symbols, (most > MAX_NODES) ? MAX_NODES : most, tree, leaves);
    }
    if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    tit_codes_close(guard, &codes);
    return status;
}

titellus_status tit_coding_read(tit_guard *guard, tit_in *in, uint64_t most_nodes, tit_coding *coding) {
    *coding = (tit_coding){0};
    uint32_t leaves = 0;
    titellus_status status = read_tree(guard, in, most_nodes, &coding->tree, &leaves);
    if (status == TITELLUS_OK) {
        status = tit_codes_read(guard, in, leaves, &coding->codes);
    }
    if (status != TITELLUS_OK) {
        tit_coding_close(guard, coding);
        return status;
    }
    for (uint32_t i = 0; i < coding->tree.count; ++i) {
        tit_read_node *n = &coding->tree.nodes[i];
        n->next = (n->property == TIT_READ_LEAF) ? coding->codes.map[n->next] : n->next;
    }
    status = tit_quick_pack(guard, coding);
    if (status != TITELLUS_OK) {
        tit_coding_close(guard, coding);
    }
    return status;
}

void tit_coding_close(tit_guard *guard, tit_coding *coding) {
    tit_guard_free(guard, coding->tree.nodes);
    tit_guard_free(guard, coding->quick_slots);
    tit_guard_free(guard, coding->quick_symbols);
    tit_codes_close(guard, &coding->codes);
    *coding = (tit_coding){0};
}

void tit_tree_prune(const tit_read_tree *tree, uint32_t channel, uint32_t stream, tit_read_tree *pruned) {
    const int32_t known[2] = {(int32_t)channel, (int32_t)stream};
    pruned->count = 1U;
    pruned->height = tree->height;
    pruned->asked = 0U;
    pruned->earlier = 0U;
    pruned->predictors = 0U;
    pruned->nodes[0].next = 0U; /* a node that waits holds its place in the whole tree */
    for (uint32_t i = 0; i < pruned->count; ++i) {
        const tit_read_node *n = &tree->nodes[pruned->nodes[i].next];
        while (n->property == TIT_CHANNEL || n->property == TIT_STREAM) {
            n = &tree->nodes[n->next + ((known[n->property] > n->value) ? 0U : 1U)];
        }
        pruned->nodes[i] = *n;
        note_node(pruned, n);
        if (n->property != TIT_READ_LEAF) {
            pruned->nodes[pruned->count].next = n->next;
            pruned->nodes[pruned->count + 1U].next = n->next + 1U;
            pruned->nodes[i].next = pruned->count;
            pruned->count += 2U;
        }
    }
}
