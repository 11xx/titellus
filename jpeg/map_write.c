#include "map_write.h"

#include "memory.h"
#include "symbols.h"

enum {
    MOST_SIMPLE = 8, /* codes that can be written as they are, in up to three bits */
    LEAST_RUN = 4,
    NUMBERS = 0, /* contexts */
    DISTANCES,
    CONTEXTS,
};

static const tit_uint_config number_config = {.split = 4, .msb = 1, .lsb = 0};

/* Turns each code into how many others came since it came last. */
static void count_moves(const uint8_t *map, uint32_t contexts, uint8_t *moves) {
    uint8_t order[TIT_MAX_CONTEXTS];
    for (uint32_t i = 0; i < TIT_MAX_CONTEXTS; ++i) {
        order[i] = (uint8_t)i;
    }
    for (uint32_t i = 0; i < contexts; ++i) {
        uint32_t at = 0;
        while (order[at] != map[i]) {
            at += 1U;
        }
        memmove(order + 1, order, at);
        order[0] = map[i];
        moves[i] = (uint8_t)at;
    }
}

/* Lists the numbers, with runs as copies of the one before. */
static bool list_numbers(const uint8_t *numbers, uint32_t count, tit_symbols *symbols) {
    if (!tit_symbols_reserve(symbols, (size_t)count + 2U)) {
        return false;
    }
    for (uint32_t i = 0; i < count;) {
        uint32_t run = 0;
        while (i > 0U && i + run < count && numbers[i + run] == numbers[i - 1U]) {
            run += 1U;
        }
        if (run >= LEAST_RUN) {
            tit_push_copy(symbols, NUMBERS, DISTANCES, run, 0U);
            i += run;
        } else {
            tit_push(symbols, NUMBERS, number_config, numbers[i]);
            i += 1U;
        }
    }
    return true;
}

/* Writes the list with codes of its own. */
static bool write_coded(const uint8_t *map, uint32_t contexts, bool with_moves, tit_bits *out, tit_pool *pool,
                        tit_code_scratch *scratch) {
    uint8_t *moves = tit_new((size_t)contexts + 1U);
    tit_symbols symbols = {.counts = tit_new_zeroed(1U, sizeof *symbols.counts)};
    tit_codes codes = {0};
    bool ok = moves != NULL && symbols.counts != NULL && tit_bits_reserve(out, 8U);
    if (ok && with_moves) {
        count_moves(map, contexts, moves);
    }
    ok = ok && list_numbers(with_moves ? moves : map, contexts, &symbols);
    if (ok) {
        tit_put(out, with_moves ? 2U : 0U, 2U);
        const tit_stream_kind kind = {
            .map = codes.map,
            .contexts = CONTEXTS,
            .has_copies = true,
            .config = number_config,
        };
        ok = tit_group_contexts(&codes, symbols.counts, CONTEXTS, true) &&
             tit_put_codes(out, pool, &codes, symbols.counts, CONTEXTS, &kind, scratch) &&
             tit_put_symbols(out, &codes, &symbols);
    }
    tit_free_codes(&codes);
    tit_drop(symbols.items);
    tit_drop(symbols.counts);
    tit_drop(moves);
    return ok;
}

static bool write_simple(const uint8_t *map, uint32_t contexts, uint32_t codes, tit_bits *out) {
    const uint32_t width = (codes <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(codes - 1U);
    if (!tit_bits_reserve(out, 8U + (size_t)contexts / 2U)) {
        return false;
    }
    tit_put(out, 1U | width << 1U, 3U);
    for (uint32_t i = 0; i < contexts; ++i) {
        tit_put(out, map[i], width);
    }
    return true;
}

static size_t bits_of(const tit_bits *b) {
    return b->len * 8U + b->count;
}

bool tij_map_write(const uint8_t *map, uint32_t contexts, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    uint32_t codes = 1;
    for (uint32_t i = 0; i < contexts; ++i) {
        codes = (map[i] >= codes) ? map[i] + 1U : codes;
    }
    if (codes == 1U) {
        return write_simple(map, contexts, codes, out);
    }
    tit_bits ways[3] = {0};
    bool ok = write_coded(map, contexts, false, &ways[0], pool, scratch) &&
              write_coded(map, contexts, true, &ways[1], pool, scratch) &&
              (codes > MOST_SIMPLE || write_simple(map, contexts, codes, &ways[2]));
    if (ok) {
        const uint32_t count = (codes > MOST_SIMPLE) ? 2U : 3U;
        uint32_t best = 0;
        for (uint32_t i = 1; i < count; ++i) {
            best = (bits_of(&ways[i]) < bits_of(&ways[best])) ? i : best;
        }
        ok = tit_put_bits(out, &ways[best]);
    }
    for (uint32_t i = 0; i < 3U; ++i) {
        tit_drop(ways[i].data);
    }
    return ok;
}
