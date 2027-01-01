#include "brotli_read.h"

#include <string.h>

#include "brotli_words.h"
#include "read_bits.h"

enum {
    LONGEST_CODE = 15,
    QUICK_BITS = 8, /* of a code that one look into a table finds */
    LENGTH_SYMBOLS = 18,
    REPEAT_LENGTH = 16,
    REPEAT_ZERO = 17,
    BYTES = 256,
    COMMANDS = 704,
    BLOCK_COUNTS = 26,
    MOST_KINDS = 256,
    MOST_SYMBOLS = COMMANDS,
    LITERAL_CONTEXTS = 64,
    DISTANCE_CONTEXTS = 4,
    RECENT = 4, /* distances that can be used again */
    SHORT_DISTANCES = 16, /* symbols for them */
    ENDLESS = 1 << 24, /* a length for the only block of a category with one kind; commands may outnumber it */
    FIRST_ROOM = 1 << 12,
};

/* A canonical prefix code. */
typedef struct code {
    uint16_t quick[1 << QUICK_BITS]; /* the length of the code above the symbol, or 0 for a longer one */
    uint16_t counts[LONGEST_CODE + 1];
    uint16_t *symbols; /* by length, and then by number */
    bool is_lone; /* the first symbol comes every time and takes no bits */
} code;

typedef struct code_set {
    code *codes;
    uint16_t *symbols;
} code_set;

/* The blocks of one category: literals, commands or distances. */
typedef struct block_state {
    uint32_t kinds;
    uint32_t kind;
    uint32_t former;
    uint32_t left;
    code_set codes; /* of the kinds, and of the lengths */
} block_state;

typedef struct meta_block {
    block_state literals;
    block_state commands;
    block_state distances;
    uint32_t postfix_bits;
    uint32_t direct;
    uint8_t modes[MOST_KINDS];
    uint8_t *literal_map;
    uint8_t *distance_map;
    uint32_t literal_codes;
    uint32_t distance_codes;
    code_set literal_set;
    code_set command_set;
    code_set distance_set;
} meta_block;

typedef struct reader {
    tit_guard *guard;
    tit_in in;
    uint8_t *out;
    size_t size;
    size_t room;
    size_t most;
    size_t window;
    uint32_t recent[RECENT]; /* the last one first */
} reader;

/* A number that starts at least and has some more bits. */
typedef struct length_range {
    uint32_t least;
    uint8_t bits;
} length_range;

static const length_range insert_lengths[24] = {
    {0, 0},   {1, 0},   {2, 0},   {3, 0},   {4, 0},     {5, 0},     {6, 1},     {8, 1},
    {10, 2},  {14, 2},  {18, 3},  {26, 3},  {34, 4},    {50, 4},    {66, 5},    {98, 5},
    {130, 6}, {194, 7}, {322, 8}, {578, 9}, {1090, 10}, {2114, 12}, {6210, 14}, {22594, 24},
};

static const length_range copy_lengths[24] = {
    {2, 0},  {3, 0},   {4, 0},   {5, 0},   {6, 0},   {7, 0},   {8, 0},     {9, 0},
    {10, 1}, {12, 1},  {14, 2},  {18, 2},  {22, 3},  {30, 3},  {38, 4},    {54, 4},
    {70, 5}, {102, 5}, {134, 6}, {198, 7}, {326, 8}, {582, 9}, {1094, 10}, {2118, 24},
};

static const length_range block_lengths[BLOCK_COUNTS] = {
    {1, 2},   {5, 2},   {9, 2},   {13, 2},    {17, 3},    {25, 3},    {33, 3},    {41, 3},     {49, 4},
    {65, 4},  {81, 4},  {97, 4},  {113, 5},   {145, 5},   {177, 5},   {209, 5},   {241, 6},    {305, 6},
    {369, 7}, {497, 8}, {753, 9}, {1265, 10}, {2289, 11}, {4337, 12}, {8433, 13}, {16625, 24},
};

static titellus_status fault(const reader *r) {
    return tit_in_failed(&r->in) ? tit_in_fault(&r->in) : TITELLUS_DAMAGED;
}

/* Fills in what a code needs beside its lengths, which are 0 for symbols that never come. False if they do not fit. */
static bool finish_code(code *c, const uint8_t *lengths, uint32_t symbols) {
    uint32_t used = 0;
    uint32_t last = 0;
    memset(c->counts, 0, sizeof c->counts);
    memset(c->quick, 0, sizeof c->quick);
    for (uint32_t s = 0; s < symbols; ++s) {
        c->counts[lengths[s]] += 1U;
        used += (lengths[s] != 0U) ? 1U : 0U;
        last = (lengths[s] != 0U) ? s : last;
    }
    c->counts[0] = 0;
    c->is_lone = used == 1U;
    if (used <= 1U) {
        c->symbols[0] = (uint16_t)last;
        return used == 1U;
    }
    uint32_t space = 1U << LONGEST_CODE;
    uint16_t next[LONGEST_CODE + 2] = {0};
    for (uint32_t n = 1; n <= LONGEST_CODE; ++n) {
        const uint32_t taken = (uint32_t)c->counts[n] << (LONGEST_CODE - n);
        if (taken > space) {
            return false;
        }
        space -= taken;
        next[n + 1U] = (uint16_t)(next[n] + c->counts[n]);
    }
    if (space != 0U) {
        return false;
    }
    for (uint32_t s = 0; s < symbols; ++s) {
        if (lengths[s] != 0U) {
            c->symbols[next[lengths[s]]++] = (uint16_t)s;
        }
    }
    uint32_t number = 0;
    uint32_t at = 0;
    for (uint32_t n = 1; n <= QUICK_BITS; ++n, number <<= 1U) {
        for (uint32_t i = 0; i < c->counts[n]; ++i, ++number, ++at) {
            uint32_t turned = 0;
            for (uint32_t b = 0; b < n; ++b) {
                turned |= (number >> b & 1U) << (n - 1U - b);
            }
            for (uint32_t k = turned; k < 1U << QUICK_BITS; k += 1U << n) {
                c->quick[k] = (uint16_t)(n << 12U | c->symbols[at]);
            }
        }
    }
    return true;
}

/* Needs 15 bits. */
static uint32_t take_symbol(const code *c, tit_in *in) {
    if (c->is_lone) {
        return c->symbols[0];
    }
    const uint32_t entry = c->quick[tit_in_peek(in, QUICK_BITS)];
    if (entry != 0U) {
        tit_in_drop(in, entry >> 12U);
        return entry & 0xFFFU;
    }
    uint32_t first = 0; /* code of this length */
    uint32_t number = 0;
    uint32_t before = 0; /* symbols with shorter codes */
    for (uint32_t n = 1; n <= LONGEST_CODE; ++n) {
        number = number << 1U | tit_in_take(in, 1U);
        first <<= 1U;
        if (number - first < c->counts[n]) {
            return c->symbols[before + number - first];
        }
        before += c->counts[n];
        first += c->counts[n];
    }
    tit_in_spoil(in);
    return 0U;
}

static uint32_t read_symbol(const code *c, tit_in *in) {
    tit_in_fill(in);
    return take_symbol(c, in);
}

static bool read_simple_code(tit_in *in, uint32_t symbols, uint8_t *lengths, code *c) {
    static const uint8_t shapes[5][4] = {{1, 0, 0, 0}, {1, 1, 0, 0}, {1, 2, 2, 0}, {2, 2, 2, 2}, {1, 2, 3, 3}};
    const uint32_t width = 32U - (uint32_t)__builtin_clz(symbols - 1U);
    const uint32_t count = tit_in_read(in, 2U) + 1U;
    uint32_t list[4];
    for (uint32_t i = 0; i < count; ++i) {
        list[i] = tit_in_read(in, width);
        for (uint32_t k = 0; k < i; ++k) {
            if (list[k] == list[i]) {
                return false;
            }
        }
        if (list[i] >= symbols) {
            return false;
        }
    }
    const uint8_t *shape = shapes[(count == 4U && tit_in_flag(in)) ? 4U : count - 1U];
    for (uint32_t i = 0; i < count; ++i) {
        lengths[list[i]] = shape[i];
    }
    return finish_code(c, lengths, symbols);
}

/* The code of the lengths of a code. */
static bool read_length_code(tit_in *in, uint32_t skipped, code *c) {
    static const uint8_t order[LENGTH_SYMBOLS] = {1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    static const uint8_t values[16] = {0, 4, 3, 2, 0, 4, 3, 1, 0, 4, 3, 2, 0, 4, 3, 5};
    static const uint8_t widths[16] = {2, 2, 2, 3, 2, 2, 2, 4, 2, 2, 2, 3, 2, 2, 2, 4};
    uint8_t lengths[LENGTH_SYMBOLS] = {0};
    uint32_t space = 32U;
    for (uint32_t i = skipped; i < LENGTH_SYMBOLS && space > 0U; ++i) {
        tit_in_fill(in);
        const uint32_t bits = tit_in_peek(in, 4U);
        tit_in_drop(in, widths[bits]);
        const uint32_t length = values[bits];
        lengths[order[i]] = (uint8_t)length;
        if (length != 0U) {
            if (32U >> length > space) {
                return false;
            }
            space -= 32U >> length;
        }
    }
    return finish_code(c, lengths, LENGTH_SYMBOLS);
}

static bool read_code(tit_in *in, uint32_t symbols, code *c) {
    uint8_t lengths[MOST_SYMBOLS] = {0};
    const uint32_t skipped = tit_in_read(in, 2U);
    if (skipped == 1U) {
        return read_simple_code(in, symbols, lengths, c);
    }
    uint16_t own_symbols[LENGTH_SYMBOLS];
    code of_lengths = {.symbols = own_symbols};
    if (!read_length_code(in, skipped, &of_lengths)) {
        return false;
    }
    uint32_t space = 1U << LONGEST_CODE;
    uint32_t last = 8; /* length that was not zero */
    uint32_t former = 0; /* the repetition before, */
    uint32_t repeated = 0; /* and how many it stood for */
    for (uint32_t s = 0; space > 0U;) {
        if (s >= symbols) {
            return false;
        }
        const uint32_t symbol = read_symbol(&of_lengths, in);
        if (symbol < REPEAT_LENGTH) {
            lengths[s++] = (uint8_t)symbol;
            former = 0;
            if (symbol != 0U) {
                last = symbol;
                if ((1U << LONGEST_CODE) >> symbol > space) {
                    return false;
                }
                space -= (1U << LONGEST_CODE) >> symbol;
            }
            continue;
        }
        const uint32_t bits = (symbol == REPEAT_LENGTH) ? 2U : 3U;
        const uint32_t before = (former == symbol) ? repeated : 0U;
        repeated = ((before > 0U) ? (before - 2U) << bits : 0U) + 3U + tit_in_read(in, bits);
        former = symbol;
        const uint32_t more = repeated - before;
        const uint32_t length = (symbol == REPEAT_LENGTH) ? last : 0U;
        if (more > symbols - s) {
            return false;
        }
        if (length != 0U) {
            const uint32_t taken = more << (LONGEST_CODE - length);
            if (taken > space) {
                return false;
            }
            space -= taken;
        }
        memset(lengths + s, (int)length, more);
        s += more;
    }
    return finish_code(c, lengths, symbols);
}

static void close_set(tit_guard *guard, code_set *set) {
    tit_guard_free(guard, set->codes);
    tit_guard_free(guard, set->symbols);
    *set = (code_set){0};
}

/* Makes room for some codes with this many symbols each. */
static titellus_status open_set(tit_guard *guard, uint32_t count, uint32_t symbols, code_set *set) {
    set->codes = tit_guard_calloc(guard, count, sizeof *set->codes);
    set->symbols = tit_guard_calloc(guard, (size_t)count * symbols, sizeof *set->symbols);
    if (set->codes == NULL || set->symbols == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = 0; i < count; ++i) {
        set->codes[i].symbols = set->symbols + (size_t)i * symbols;
    }
    return TITELLUS_OK;
}

static titellus_status read_set(reader *r, uint32_t count, uint32_t symbols, code_set *set) {
    const titellus_status status = open_set(r->guard, count, symbols, set);
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (!read_code(&r->in, symbols, &set->codes[i]) || tit_in_failed(&r->in)) {
            return fault(r);
        }
    }
    return status;
}

/* A number from 1 to 256. */
static uint32_t read_count(tit_in *in) {
    if (!tit_in_flag(in)) {
        return 1U;
    }
    const uint32_t bits = tit_in_read(in, 3U);
    return (1U << bits) + 1U + tit_in_read(in, bits);
}

static uint32_t read_range(tit_in *in, const length_range *range) {
    return range->least + tit_in_read(in, range->bits);
}

static titellus_status read_blocks(reader *r, block_state *b) {
    *b = (block_state){.kinds = read_count(&r->in), .former = 1U, .left = ENDLESS};
    if (b->kinds == 1U) {
        return TITELLUS_OK;
    }
    const titellus_status status = open_set(r->guard, 2U, MOST_KINDS + 2U, &b->codes);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!read_code(&r->in, b->kinds + 2U, &b->codes.codes[0]) || !read_code(&r->in, BLOCK_COUNTS, &b->codes.codes[1])) {
        return fault(r);
    }
    b->left = read_range(&r->in, &block_lengths[read_symbol(&b->codes.codes[1], &r->in)]);
    return TITELLUS_OK;
}

/* Goes to the next block of a category. One kind has no codes for that: its only block goes on. */
static void next_block(reader *r, block_state *b) {
    if (b->kinds == 1U) {
        b->left = ENDLESS;
        return;
    }
    const uint32_t symbol = read_symbol(&b->codes.codes[0], &r->in);
    const uint32_t next = b->kind + 1U;
    const uint32_t kind = (symbol == 0U) ? b->former : (symbol > 1U) ? symbol - 2U : (next == b->kinds) ? 0U : next;
    b->former = b->kind;
    b->kind = kind;
    b->left = read_range(&r->in, &block_lengths[read_symbol(&b->codes.codes[1], &r->in)]);
}

/* Counts an item of a block, and goes to the next block before it when there is none left. */
static inline void count_item(reader *r, block_state *b) {
    if (__builtin_expect(b->left == 0U, 0)) {
        next_block(r, b);
    }
    b->left -= 1U;
}

static void undo_moves(uint8_t *map, uint32_t size) {
    uint8_t order[MOST_KINDS];
    for (uint32_t i = 0; i < MOST_KINDS; ++i) {
        order[i] = (uint8_t)i;
    }
    for (uint32_t i = 0; i < size; ++i) {
        const uint8_t from = map[i];
        const uint8_t value = order[from];
        map[i] = value;
        memmove(order + 1, order, from);
        order[0] = value;
    }
}

/* Reads which code each context has. */
static titellus_status read_map(reader *r, uint32_t size, uint32_t *codes, uint8_t **map) {
    enum { MOST_RUNS = 16 };
    *codes = read_count(&r->in);
    *map = tit_guard_calloc(r->guard, size, 1U);
    if (*map == NULL) {
        return tit_guard_status(r->guard);
    }
    if (*codes == 1U) {
        return TITELLUS_OK;
    }
    const uint32_t runs = tit_in_flag(&r->in) ? tit_in_read(&r->in, 4U) + 1U : 0U;
    uint16_t symbols[MOST_KINDS + MOST_RUNS];
    code c = {.symbols = symbols};
    if (!read_code(&r->in, *codes + runs, &c)) {
        return fault(r);
    }
    for (uint32_t i = 0; i < size;) {
        const uint32_t symbol = read_symbol(&c, &r->in);
        if (symbol == 0U || symbol > runs) {
            (*map)[i++] = (uint8_t)((symbol == 0U) ? 0U : symbol - runs);
            continue;
        }
        const uint32_t zeros = (1U << symbol) + tit_in_read(&r->in, symbol);
        if (zeros > size - i) {
            return fault(r);
        }
        i += zeros;
    }
    if (tit_in_flag(&r->in)) {
        undo_moves(*map, size);
    }
    return TITELLUS_OK;
}

static titellus_status read_front(reader *r, meta_block *m) {
    titellus_status status = read_blocks(r, &m->literals);
    status = (status == TITELLUS_OK) ? read_blocks(r, &m->commands) : status;
    status = (status == TITELLUS_OK) ? read_blocks(r, &m->distances) : status;
    if (status != TITELLUS_OK) {
        return status;
    }
    m->postfix_bits = tit_in_read(&r->in, 2U);
    m->direct = tit_in_read(&r->in, 4U) << m->postfix_bits;
    for (uint32_t i = 0; i < m->literals.kinds; ++i) {
        m->modes[i] = (uint8_t)tit_in_read(&r->in, 2U);
    }
    status = read_map(r, m->literals.kinds * LITERAL_CONTEXTS, &m->literal_codes, &m->literal_map);
    if (status == TITELLUS_OK) {
        status = read_map(r, m->distances.kinds * DISTANCE_CONTEXTS, &m->distance_codes, &m->distance_map);
    }
    if (status == TITELLUS_OK) {
        status = read_set(r, m->literal_codes, BYTES, &m->literal_set);
    }
    if (status == TITELLUS_OK) {
        status = read_set(r, m->commands.kinds, COMMANDS, &m->command_set);
    }
    if (status == TITELLUS_OK) {
        const uint32_t symbols = SHORT_DISTANCES + m->direct + (48U << m->postfix_bits);
        status = read_set(r, m->distance_codes, symbols, &m->distance_set);
    }
    return status;
}

static void close_meta_block(tit_guard *guard, meta_block *m) {
    close_set(guard, &m->literals.codes);
    close_set(guard, &m->commands.codes);
    close_set(guard, &m->distances.codes);
    close_set(guard, &m->literal_set);
    close_set(guard, &m->command_set);
    close_set(guard, &m->distance_set);
    tit_guard_free(guard, m->literal_map);
    tit_guard_free(guard, m->distance_map);
}

/* What the last byte tells about the next one when it is text, */
static uint32_t text_kind(uint32_t byte) {
    /* clang-format off */
    static const uint8_t kinds[128] = {
         0,  0,  0,  0,  0,  0,  0,  0,  0,  4,  4,  0,  0,  4,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         8, 12, 16, 12, 12, 20, 12, 16, 24, 28, 12, 12, 32, 12, 36, 12,
        44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 32, 32, 24, 40, 28, 12,
        12, 48, 52, 52, 52, 48, 52, 52, 52, 48, 52, 52, 52, 52, 52, 48,
        52, 52, 52, 52, 52, 48, 52, 52, 52, 52, 52, 24, 12, 28, 12, 12,
        12, 56, 60, 60, 60, 56, 60, 60, 60, 56, 60, 60, 60, 60, 60, 56,
        60, 60, 60, 60, 60, 56, 60, 60, 60, 60, 60, 24, 12, 28, 12,  0,
    };
    /* clang-format on */
    return (byte < 128U) ? kinds[byte] : (byte < 192U) ? byte & 1U : 2U + (byte & 1U);
}

/* and the one before that. */
static uint32_t former_text_kind(uint32_t byte) {
    if (byte >= 224U) {
        return 2U;
    }
    if (byte <= 32U || byte >= 127U) {
        return 0U;
    }
    if (byte >= 'a' && byte <= 'z') {
        return 3U;
    }
    return ((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z')) ? 2U : 1U;
}

/* How large a byte is as a number with a sign. */
static uint32_t signed_kind(uint32_t byte) {
    if (byte < 128U) {
        return (byte == 0U) ? 0U : (byte < 16U) ? 1U : (byte < 64U) ? 2U : 3U;
    }
    return (byte == 255U) ? 7U : (byte >= 240U) ? 6U : (byte >= 192U) ? 5U : 4U;
}

static uint32_t literal_context(uint32_t mode, uint32_t last, uint32_t former) {
    switch (mode) {
    case 0U:
        return last & 63U;
    case 1U:
        return last >> 2U;
    case 2U:
        return text_kind(last) | former_text_kind(former);
    default:
        return signed_kind(last) << 3U | signed_kind(former);
    }
}

static titellus_status make_room(reader *r, size_t more) {
    if (more > r->most - r->size) {
        return TITELLUS_DAMAGED;
    }
    if (more > r->room - r->size) {
        const size_t need = r->size + more;
        const size_t larger = (need < SIZE_MAX / 4U) ? need + need / 2U + FIRST_ROOM : need;
        const size_t room = (larger < r->most) ? larger : r->most;
        uint8_t *grown = tit_guard_grow(r->guard, r->out, room, 1U);
        if (grown == NULL) {
            return tit_guard_status(r->guard);
        }
        r->out = grown;
        r->room = room;
    }
    return TITELLUS_OK;
}

/* Reads a distance, which stays 0 when the file is wrong. is_last tells that it is the one before. */
static uint32_t read_distance(reader *r, meta_block *m, uint32_t copied, bool *is_last) {
    count_item(r, &m->distances);
    const uint32_t context = (copied > 4U) ? 3U : copied - 2U;
    const uint32_t number = m->distance_map[m->distances.kind * DISTANCE_CONTEXTS + context];
    const uint32_t symbol = read_symbol(&m->distance_set.codes[number], &r->in);
    *is_last = symbol == 0U;
    if (symbol < SHORT_DISTANCES) {
        static const uint8_t places[SHORT_DISTANCES] = {0, 1, 2, 3, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1};
        static const int8_t offsets[SHORT_DISTANCES] = {0, 0, 0, 0, -1, 1, -2, 2, -3, 3, -1, 1, -2, 2, -3, 3};
        const int64_t distance = (int64_t)r->recent[places[symbol]] + offsets[symbol];
        return (distance > 0) ? (uint32_t)distance : 0U;
    }
    if (symbol < SHORT_DISTANCES + m->direct) {
        return symbol - SHORT_DISTANCES + 1U;
    }
    const uint32_t rest = symbol - SHORT_DISTANCES - m->direct;
    const uint32_t bits = 1U + (rest >> (m->postfix_bits + 1U));
    const uint32_t high = rest >> m->postfix_bits;
    const uint32_t offset = ((2U + (high & 1U)) << bits) - 4U;
    const uint32_t more = tit_in_read(&r->in, bits);
    return ((offset + more) << m->postfix_bits) + (rest & ((1U << m->postfix_bits) - 1U)) + m->direct + 1U;
}

static void read_literals(reader *r, meta_block *m, uint32_t count) {
    uint32_t last = (r->size > 0U) ? r->out[r->size - 1U] : 0U;
    uint32_t former = (r->size > 1U) ? r->out[r->size - 2U] : 0U;
    for (uint32_t i = 0; i < count; ++i) {
        count_item(r, &m->literals);
        const uint32_t kind = m->literals.kind;
        const uint32_t context = literal_context(m->modes[kind], last, former);
        const uint32_t byte =
            read_symbol(&m->literal_set.codes[m->literal_map[kind * LITERAL_CONTEXTS + context]], &r->in);
        r->out[r->size++] = (uint8_t)byte;
        former = last;
        last = byte;
    }
}

/* Splits the symbol of a command. False when the distance before is used again without saying so. */
static bool split_command(uint32_t symbol, uint32_t *insert, uint32_t *copy) {
    static const uint8_t inserts[11] = {0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16};
    static const uint8_t copies[11] = {0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16};
    *insert = inserts[symbol >> 6U] + (symbol >> 3U & 7U);
    *copy = copies[symbol >> 6U] + (symbol & 7U);
    return symbol >= 128U;
}

/* Copies from what is there, or a word that everybody knows. There is room for all that the meta-block still gives. */
static bool copy(reader *r, uint32_t distance, uint32_t length, bool is_last, size_t end) {
    const size_t farthest = (r->size < r->window) ? r->size : r->window;
    if (distance == 0U) {
        return false;
    }
    if (distance > farthest) {
        uint8_t word[TIJ_WORD_ROOM];
        uint32_t size;
        if (!tij_brotli_word(length, distance - (uint32_t)farthest - 1U, word, &size) || size > end - r->size) {
            return false;
        }
        memcpy(r->out + r->size, word, size);
        r->size += size;
        return true;
    }
    if (length > end - r->size) {
        return false;
    }
    if (!is_last) {
        memmove(r->recent + 1, r->recent, (RECENT - 1) * sizeof *r->recent);
        r->recent[0] = distance;
    }
    uint8_t *to = r->out + r->size;
    for (uint32_t i = 0; i < length; ++i) {
        to[i] = *(to + i - distance);
    }
    r->size += length;
    return true;
}

static titellus_status read_commands(reader *r, meta_block *m, size_t length) {
    const size_t end = r->size + length;
    while (r->size < end) {
        uint32_t insert;
        uint32_t copied;
        count_item(r, &m->commands);
        const uint32_t symbol = read_symbol(&m->command_set.codes[m->commands.kind], &r->in);
        const bool says_distance = split_command(symbol, &insert, &copied);
        const uint32_t literals = read_range(&r->in, &insert_lengths[insert]);
        copied = read_range(&r->in, &copy_lengths[copied]);
        if (literals > end - r->size || tit_in_failed(&r->in)) {
            return fault(r);
        }
        read_literals(r, m, literals);
        if (r->size == end) {
            break;
        }
        bool is_last = true;
        const uint32_t distance = says_distance ? read_distance(r, m, copied, &is_last) : r->recent[0];
        if (tit_in_failed(&r->in) || !copy(r, distance, copied, is_last, end)) {
            return fault(r);
        }
    }
    return tit_in_failed(&r->in) ? tit_in_fault(&r->in) : TITELLUS_OK;
}

static titellus_status read_plain(reader *r, size_t length) {
    if (!tit_in_align(&r->in)) {
        return fault(r);
    }
    const uint8_t *from = tit_in_place(&r->in);
    if (length > (size_t)(r->in.end - from)) {
        return TITELLUS_CUT_OFF;
    }
    memcpy(r->out + r->size, from, length);
    r->size += length;
    r->in = tit_in_open(from + length, (size_t)(r->in.end - from) - length);
    return TITELLUS_OK;
}

/* A block that only holds bytes for others to know about. */
static titellus_status skip_notes(reader *r) {
    if (tit_in_flag(&r->in)) {
        return fault(r);
    }
    const uint32_t bytes = tit_in_read(&r->in, 2U);
    size_t length = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
        length |= (size_t)tit_in_read(&r->in, 8U) << 8U * i;
    }
    if ((bytes > 1U && length >> 8U * (bytes - 1U) == 0U) || !tit_in_align(&r->in)) {
        return fault(r);
    }
    length += (bytes > 0U) ? 1U : 0U;
    const uint8_t *from = tit_in_place(&r->in);
    if (length > (size_t)(r->in.end - from)) {
        return TITELLUS_CUT_OFF;
    }
    r->in = tit_in_open(from + length, (size_t)(r->in.end - from) - length);
    return TITELLUS_OK;
}

static titellus_status read_meta_block(reader *r, bool *is_last) {
    *is_last = tit_in_flag(&r->in);
    if (*is_last && tit_in_flag(&r->in)) {
        return TITELLUS_OK;
    }
    const uint32_t nibbles = tit_in_read(&r->in, 2U) + 4U;
    if (nibbles == 7U) {
        return skip_notes(r);
    }
    const uint32_t length = tit_in_read(&r->in, 4U * nibbles);
    if (nibbles > 4U && length >> 4U * (nibbles - 1U) == 0U) {
        return fault(r);
    }
    const bool is_plain = !*is_last && tit_in_flag(&r->in);
    if (tit_in_failed(&r->in) || !tit_guard_spend(r->guard, 0U)) {
        return tit_in_failed(&r->in) ? tit_in_fault(&r->in) : tit_guard_status(r->guard);
    }
    titellus_status status = make_room(r, (size_t)length + 1U);
    if (status != TITELLUS_OK || is_plain) {
        return (status == TITELLUS_OK) ? read_plain(r, (size_t)length + 1U) : status;
    }
    meta_block *m = tit_guard_calloc(r->guard, 1U, sizeof *m);
    if (m == NULL) {
        return tit_guard_status(r->guard);
    }
    status = read_front(r, m);
    if (status == TITELLUS_OK) {
        status = read_commands(r, m, (size_t)length + 1U);
    }
    close_meta_block(r->guard, m);
    tit_guard_free(r->guard, m);
    return status;
}

/* The logarithm of the window, or 0 when the file is wrong. */
static uint32_t read_window(tit_in *in) {
    if (!tit_in_flag(in)) {
        return 16U;
    }
    const uint32_t high = tit_in_read(in, 3U);
    if (high != 0U) {
        return 17U + high;
    }
    const uint32_t low = tit_in_read(in, 3U);
    return (low == 0U) ? 17U : (low == 1U) ? 0U : 8U + low;
}

titellus_status tij_brotli_read(tit_guard *guard, const uint8_t *data, size_t size, size_t most, uint8_t **out,
                                size_t *out_size) {
    reader r = {.guard = guard, .in = tit_in_open(data, size), .most = most, .recent = {4U, 11U, 15U, 16U}};
    const uint32_t window = read_window(&r.in);
    titellus_status status = (window == 0U || tit_in_failed(&r.in)) ? fault(&r) : TITELLUS_OK;
    r.window = ((size_t)1 << window) - 16U;
    for (bool is_last = false; !is_last && status == TITELLUS_OK;) {
        status = read_meta_block(&r, &is_last);
        status = (status == TITELLUS_OK && tit_in_failed(&r.in)) ? tit_in_fault(&r.in) : status;
    }
    if (status == TITELLUS_OK && !tit_in_align(&r.in)) {
        status = fault(&r);
    }
    if (status == TITELLUS_OK && r.out == NULL) { /* nothing is there, but not null */
        r.out = tit_guard_alloc(guard, 1U, 1U);
        status = (r.out == NULL) ? tit_guard_status(guard) : TITELLUS_OK;
    }
    if (status != TITELLUS_OK) {
        tit_guard_free(guard, r.out);
        return status;
    }
    *out = r.out;
    *out_size = r.size;
    return TITELLUS_OK;
}
