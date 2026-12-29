#include "brotli_write.h"

#include "memory.h"

enum {
    LITERALS = 256,
    COMMANDS = 704,
    DISTANCES = 64, /* 16 for distances that were used before, and 48 for others */
    SHORT_DISTANCES = 16,
    LAST_DISTANCE = 4, /* that a stream starts with */
    LENGTH_CODES = 24,
    HASH_BITS = 15,
    LEAST_COPY = 4,
    LEAST_FAR_COPY = 6, /* from further back than FAR */
    FAR = 1 << 14,
    TRIES = 48,
    ENOUGH = 128, /* bytes of a copy that end the search for a longer one */
    MOST_BLOCK = 1 << 24,
    MOST_PLAIN = 1 << 24,
    WINDOW_BITS = 22,
    SMALL_FRONT = 64,
};

/* Where the lengths of each code begin, and how many more bits they have. */
static const uint16_t insert_starts[LENGTH_CODES] = {0,  1,  2,  3,  4,   5,   6,   8,   10,   14,   18,   26,
                                                     34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594};
static const uint8_t insert_bits[LENGTH_CODES] = {0, 0, 0, 0, 0, 0, 1, 1, 2,  2,  3,  3,
                                                  4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24};
static const uint16_t copy_starts[LENGTH_CODES] = {2,  3,  4,  5,  6,  7,   8,   9,   10,  12,  14,   18,
                                                   22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118};
static const uint8_t copy_bits[LENGTH_CODES] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2,  2,
                                                3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24};

/* Bytes as they are, and then a copy from further back. */
typedef struct command {
    uint32_t insert;
    uint32_t copy; /* 0 for the last one */
    uint32_t distance;
    uint16_t symbol;
    uint8_t distance_symbol;
    bool says_distance;
} command;

typedef struct packer {
    const uint8_t *data;
    uint32_t size;
    command *commands;
    uint32_t count;
    uint32_t literal_counts[LITERALS];
    uint32_t command_counts[COMMANDS];
    uint32_t distance_counts[DISTANCES];
    tit_code_scratch scratch;
} packer;

static uint32_t code_of(const uint16_t *starts, uint32_t length) {
    uint32_t code = LENGTH_CODES - 1;
    while (starts[code] > length) {
        code -= 1U;
    }
    return code;
}

/* The symbol for the codes of both lengths. That a distance is the last one again only some can say. */
static uint32_t command_symbol(uint32_t insert, uint32_t copy, bool says_distance) {
    static const uint16_t cells[3][3] = {{128, 192, 384}, {256, 320, 512}, {448, 576, 640}};
    const uint32_t start = says_distance ? cells[insert >> 3U][copy >> 3U] : (copy >> 3U) * 64U;
    return start + (insert & 7U) * 8U + (copy & 7U);
}

static uint32_t distance_bits(uint32_t distance) {
    return 30U - (uint32_t)__builtin_clz(distance + 3U);
}

static void put_command(packer *p, uint32_t at, uint32_t insert, uint32_t copy, uint32_t distance, uint32_t *last) {
    const uint32_t insert_code = code_of(insert_starts, insert);
    const uint32_t copy_code = (copy > 0U) ? code_of(copy_starts, copy) : 0U;
    const bool is_last = distance == *last || copy == 0U;
    const bool is_silent = is_last && insert_code < 8U && copy_code < 16U;
    command c = {.insert = insert, .copy = copy, .distance = distance, .says_distance = !is_silent && copy > 0U};
    c.symbol = (uint16_t)command_symbol(insert_code, copy_code, !is_silent);
    p->command_counts[c.symbol] += 1U;
    for (uint32_t i = 0; i < insert; ++i) {
        p->literal_counts[p->data[at + i]] += 1U;
    }
    if (c.says_distance) {
        const uint32_t bits = distance_bits(distance);
        c.distance_symbol =
            (uint8_t)(is_last ? 0U : SHORT_DISTANCES + 2U * (bits - 1U) + ((distance + 3U) >> bits & 1U));
        p->distance_counts[c.distance_symbol] += 1U;
    }
    *last = (copy > 0U) ? distance : *last;
    p->commands[p->count++] = c;
}

static uint32_t hash_of(const uint8_t *p) {
    uint32_t word;
    memcpy(&word, p, sizeof word);
    return word * 0x9E3779B1U >> (32U - HASH_BITS);
}

static uint32_t match_length(const uint8_t *a, const uint8_t *b, uint32_t most) {
    uint32_t n = 0;
    while (n < most && a[n] == b[n]) {
        n += 1U;
    }
    return n;
}

/* Places with the same hash, as a chain from the last one back. */
typedef struct chains {
    int32_t heads[1 << HASH_BITS];
    int32_t *before; /* for each place */
} chains;

typedef struct match {
    uint32_t length;
    uint32_t distance;
} match;

static match find_match(const packer *p, const chains *c, uint32_t at, uint32_t last) {
    enum { WINDOW = (1 << WINDOW_BITS) - 16 };
    const uint32_t most = p->size - at;
    match best = {0};
    if (last <= at) {
        const uint32_t length = match_length(p->data + at - last, p->data + at, most);
        best = (length >= LEAST_COPY - 1) ? (match){length, last} : best;
    }
    int32_t from = c->heads[hash_of(p->data + at)];
    for (uint32_t i = 0; i < TRIES && from >= 0 && best.length < ENOUGH; ++i, from = c->before[from]) {
        const uint32_t distance = at - (uint32_t)from;
        if (distance > WINDOW) {
            break;
        }
        const uint32_t length = match_length(p->data + from, p->data + at, most);
        const uint32_t least = (distance > FAR) ? LEAST_FAR_COPY : LEAST_COPY;
        const uint32_t bonus = (best.distance == last) ? 1U : 0U; /* since the same distance is nearly free */
        if (length >= least && length > best.length + bonus) {
            best = (match){length, distance};
        }
    }
    return best;
}

/* Finds copies, each of which waits for whether a longer one starts right behind it. */
static void find_commands(packer *p, chains *c) {
    uint32_t last = LAST_DISTANCE;
    uint32_t begin = 0; /* of bytes without a command */
    memset(c->heads, 0xFF, sizeof c->heads);
    for (uint32_t at = 0; at + LEAST_COPY <= p->size;) {
        match m = find_match(p, c, at, last);
        const uint32_t hash = hash_of(p->data + at);
        c->before[at] = c->heads[hash];
        c->heads[hash] = (int32_t)at;
        if (m.length == 0U) {
            at += 1U;
            continue;
        }
        if (m.length < ENOUGH && at + 1U + LEAST_COPY <= p->size) {
            const match next = find_match(p, c, at + 1U, last);
            if (next.length > m.length + 1U) {
                at += 1U;
                continue;
            }
        }
        put_command(p, begin, at - begin, m.length, m.distance, &last);
        const uint32_t end = at + m.length;
        for (at += 1U; at < end; ++at) {
            if (at + LEAST_COPY <= p->size) {
                const uint32_t h = hash_of(p->data + at);
                c->before[at] = c->heads[h];
                c->heads[h] = (int32_t)at;
            }
        }
        begin = end;
    }
    if (begin < p->size) {
        put_command(p, begin, p->size - begin, 0U, 0U, &last);
    }
}

/* Appends a code for all symbols that occur. A code without any is told as one that knows the first symbol. */
static bool put_code(tit_bits *out, uint32_t *counts, uint32_t symbols, tit_prefix_code *codes,
                     tit_code_scratch *scratch) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < symbols; ++i) {
        used += (counts[i] != 0U) ? 1U : 0U;
    }
    counts[0] += (used == 0U) ? 1U : 0U;
    tit_build_code(counts, symbols, codes, scratch);
    /* A list of up to four symbols names them with all bits of the alphabet. A longer one ends with the last symbol. */
    return tit_put_code(out, counts, codes, (used <= 4U) ? symbols : tit_alphabet_size(counts, symbols), scratch);
}

static void put_symbol(tit_bits *out, tit_prefix_code code) {
    tit_put(out, code.bits, code.len);
}

static bool put_commands(packer *p, tit_bits *out) {
    tit_prefix_code literals[LITERALS];
    tit_prefix_code commands[COMMANDS];
    tit_prefix_code distances[DISTANCES];
    if (!put_code(out, p->literal_counts, LITERALS, literals, &p->scratch) ||
        !put_code(out, p->command_counts, COMMANDS, commands, &p->scratch) ||
        !put_code(out, p->distance_counts, DISTANCES, distances, &p->scratch) ||
        !tit_bits_reserve(out, (size_t)p->size * 2U + (size_t)p->count * 16U + SMALL_FRONT)) {
        return false;
    }
    const uint8_t *at = p->data;
    for (uint32_t i = 0; i < p->count; ++i) {
        const command *c = &p->commands[i];
        const uint32_t insert = code_of(insert_starts, c->insert);
        put_symbol(out, commands[c->symbol]);
        tit_put(out, c->insert - insert_starts[insert], insert_bits[insert]);
        if (c->copy > 0U) {
            const uint32_t copy = code_of(copy_starts, c->copy);
            tit_put(out, c->copy - copy_starts[copy], copy_bits[copy]);
        }
        for (uint32_t k = 0; k < c->insert; ++k) {
            put_symbol(out, literals[*at++]);
        }
        at += c->copy;
        if (c->says_distance) {
            put_symbol(out, distances[c->distance_symbol]);
            if (c->distance_symbol >= SHORT_DISTANCES) {
                const uint32_t bits = distance_bits(c->distance);
                tit_put(out, (c->distance + 3U) & ((1U << bits) - 1U), bits);
            }
        }
    }
    return true;
}

/* Appends the length of a block less one, in four to six groups of four bits. */
static void put_length(tit_bits *out, uint32_t length) {
    const uint32_t groups = (length - 1U < 1U << 16U) ? 4U : (length - 1U < 1U << 20U) ? 5U : 6U;
    tit_put(out, groups - 4U, 2U);
    tit_put(out, length - 1U, 4U * groups);
}

static bool put_packed(const uint8_t *data, uint32_t size, tit_bits *out) {
    packer *p = tit_new_zeroed(1U, sizeof *p);
    chains *c = tit_new(sizeof *c);
    int32_t *before = tit_new((size_t)size * sizeof *before);
    command *commands = tit_new(((size_t)size / (LEAST_COPY - 1) + 2U) * sizeof *commands);
    bool ok = p != NULL && c != NULL && before != NULL && commands != NULL && tit_bits_reserve(out, SMALL_FRONT);
    if (ok) {
        c->before = before;
        p->data = data;
        p->size = size;
        p->commands = commands;
        find_commands(p, c);
        tit_put(out, 1U, 2U); /* the last block, which is not empty */
        put_length(out, size);
        tit_put(out, 0U, 3U); /* one kind of block for literals, commands and distances */
        tit_put(out, 0U, 6U); /* no other forms of distances */
        tit_put(out, 0U, 2U); /* contexts, of which nothing is made: */
        tit_put(out, 0U, 2U); /* one code for all literals, and one for all distances */
        ok = put_commands(p, out);
    }
    tit_drop(commands);
    tit_drop(before);
    tit_drop(c);
    tit_drop(p);
    if (ok) {
        tit_align(out);
    }
    return ok;
}

static bool put_plain(const uint8_t *data, size_t size, tit_bits *out) {
    for (size_t at = 0; at < size;) {
        const size_t length = (size - at < MOST_PLAIN) ? size - at : MOST_PLAIN;
        if (!tit_bits_reserve(out, length + SMALL_FRONT)) {
            return false;
        }
        tit_put(out, 0U, 1U); /* not the last block */
        put_length(out, (uint32_t)length);
        tit_put(out, 1U, 1U); /* as it is */
        tit_align(out);
        memcpy(out->data + out->len, data + at, length);
        out->len += length;
        at += length;
    }
    if (!tit_bits_reserve(out, SMALL_FRONT)) {
        return false;
    }
    tit_put(out, 3U, 2U); /* the last block, which is empty */
    tit_align(out);
    return true;
}

bool tij_brotli_write(const uint8_t *data, size_t size, tit_bits *out) {
    const size_t start = out->len;
    if (!tit_bits_reserve(out, SMALL_FRONT)) {
        return false;
    }
    static const uint8_t window = (WINDOW_BITS - 17) << 1 | 1;
    if (size > 0U && size <= MOST_BLOCK) {
        tit_put(out, window, 4U);
        if (!put_packed(data, (uint32_t)size, out)) {
            return false;
        }
        if (out->len - start <= size) {
            return true;
        }
        out->len = start;
    }
    tit_put(out, window, 4U);
    return put_plain(data, size, out);
}
