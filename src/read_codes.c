#include "read_codes.h"

enum {
    LOG_CODES = 14,
    LOG_CODE_BITS = 7,
    LOG_RUN = 13, /* in place of a logarithm: repeats the frequency before it */
    MIN_RUN = 4,
    MIN_ANS_SYMBOLS = 3,
    LENGTH_SYMBOLS = 18,
    SHORT_CODE_PLACES = 8, /* in the table of a code with up to four symbols */
    LENGTH_BITS = 5, /* the longest code of a code length */
    LENGTH_REPEAT = 16, /* repeats the last length that was not zero */
    LENGTH_ZEROS = 17,
    SPARSE_BLOCKS = 32, /* of a window that is mostly zeros, to begin with */
    FULL = 1 << TIT_PREFIX_MAX_BITS, /* the share of all codes of a prefix code together */
};

/* The code of each logarithm of a frequency, rounded down and plus one; 0 is a symbol that never comes. */
static const tit_prefix_code log_codes[LOG_CODES] = {
    {17U, 5U}, {11U, 4U}, {15U, 4U}, {3U, 4U}, {9U, 4U},  {7U, 4U}, {4U, 3U},
    {2U, 3U},  {5U, 3U},  {6U, 3U},  {0U, 3U}, {33U, 6U}, {1U, 7U}, {65U, 7U},
};

/* Columns and rows of the near distances, the most likely ones first. */
static const int8_t near_distances[TIT_NEAR_DISTANCES][2] = {
    {0, 1},  {1, 0},  {1, 1},  {-1, 1}, {0, 2},  {2, 0},  {1, 2},  {-1, 2}, {2, 1},  {-2, 1}, {2, 2}, {-2, 2},
    {0, 3},  {3, 0},  {1, 3},  {-1, 3}, {3, 1},  {-3, 1}, {2, 3},  {-2, 3}, {3, 2},  {-3, 2}, {0, 4}, {4, 0},
    {1, 4},  {-1, 4}, {4, 1},  {-4, 1}, {3, 3},  {-3, 3}, {2, 4},  {-2, 4}, {4, 2},  {-4, 2}, {0, 5}, {3, 4},
    {-3, 4}, {4, 3},  {-4, 3}, {5, 0},  {1, 5},  {-1, 5}, {5, 1},  {-5, 1}, {2, 5},  {-2, 5}, {5, 2}, {-5, 2},
    {4, 4},  {-4, 4}, {3, 5},  {-3, 5}, {5, 3},  {-5, 3}, {0, 6},  {6, 0},  {1, 6},  {-1, 6}, {6, 1}, {-6, 1},
    {2, 6},  {-2, 6}, {6, 2},  {-6, 2}, {4, 5},  {-4, 5}, {5, 4},  {-5, 4}, {3, 6},  {-3, 6}, {6, 3}, {-6, 3},
    {0, 7},  {7, 0},  {1, 7},  {-1, 7}, {5, 5},  {-5, 5}, {7, 1},  {-7, 1}, {4, 6},  {-4, 6}, {6, 4}, {-6, 4},
    {2, 7},  {-2, 7}, {7, 2},  {-7, 2}, {3, 7},  {-3, 7}, {7, 3},  {-7, 3}, {5, 6},  {-5, 6}, {6, 5}, {-6, 5},
    {8, 0},  {4, 7},  {-4, 7}, {7, 4},  {-7, 4}, {8, 1},  {8, 2},  {6, 6},  {-6, 6}, {8, 3},  {5, 7}, {-5, 7},
    {7, 5},  {-7, 5}, {8, 4},  {6, 7},  {-6, 7}, {7, 6},  {-7, 6}, {8, 5},  {7, 7},  {-7, 7}, {8, 6}, {8, 7},
};

static uint32_t ceil_log2(uint32_t v) {
    return (v <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(v - 1U);
}

/* A number whose width comes first, in this many bits. */
static uint32_t read_small(tit_in *in, uint32_t width_bits) {
    if (!tit_in_flag(in)) {
        return 0U;
    }
    const uint32_t n = tit_in_take(in, width_bits);
    return (1U << n) + tit_in_take(in, n);
}

/* All tokens stand for themselves when the split lies above the alphabet. */
static bool read_config(tit_in *in, uint32_t log_alphabet, tit_uint_config *config) {
    const uint32_t split = tit_in_read(in, ceil_log2(log_alphabet + 1U));
    uint32_t msb = 0;
    uint32_t lsb = 0;
    if (split != log_alphabet) {
        msb = tit_in_read(in, ceil_log2(split + 1U));
        if (msb > split) {
            return false;
        }
        lsb = tit_in_read(in, ceil_log2(split - msb + 1U));
    }
    *config = (tit_uint_config){.split = (uint8_t)split, .msb = (uint8_t)msb, .lsb = (uint8_t)lsb};
    return msb + lsb <= split;
}

/* Frequencies that are written as their logarithms, runs of equal ones, and then the bits below the first one. */
static bool read_frequency_list(tit_in *in, uint32_t alphabet, uint32_t *freq) {
    uint32_t precision = 0;
    while (precision < 3U && tit_in_flag(in)) {
        precision += 1U;
    }
    precision = (tit_in_read(in, precision) | 1U << precision) - 1U;
    if (precision > TIT_ANS_LOG_SCALE + 1U) {
        return false;
    }
    uint8_t kinds[1 << LOG_CODE_BITS];
    for (uint32_t k = 0; k < LOG_CODES; ++k) {
        for (uint32_t i = log_codes[k].bits; i < 1U << LOG_CODE_BITS; i += 1U << log_codes[k].len) {
            kinds[i] = (uint8_t)k;
        }
    }
    const uint32_t symbols = read_small(in, 3U) + MIN_ANS_SYMBOLS;
    uint8_t logs[TIT_ANS_ALPHABET + MIN_ANS_SYMBOLS] = {0};
    uint32_t implied = 0; /* the first of the largest logarithms, whose frequency is what the others leave */
    uint32_t runs[TIT_ANS_ALPHABET + MIN_ANS_SYMBOLS] = {0};
    if (symbols > alphabet) {
        return false;
    }
    for (uint32_t s = 0; s < symbols; ++s) {
        tit_in_fill(in);
        const uint32_t kind = kinds[tit_in_peek(in, LOG_CODE_BITS)];
        tit_in_drop(in, log_codes[kind].len);
        logs[s] = (uint8_t)kind;
        if (kind == LOG_RUN) {
            runs[s] = read_small(in, 3U) + MIN_RUN;
            s += runs[s] - 1U;
        } else if (kind > logs[implied] || logs[implied] == LOG_RUN) {
            implied = s;
        }
    }
    if (logs[implied] == LOG_RUN || logs[implied + 1U] == LOG_RUN) {
        return false;
    }
    uint32_t sum = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        if (runs[s] != 0U) {
            const uint32_t same = (s > 0U) ? freq[s - 1U] : 0U;
            for (const uint32_t end = s + runs[s]; s < end && s < symbols; ++s) {
                freq[s] = same;
                sum += same;
            }
            s -= 1U;
            continue;
        }
        if (s == implied || logs[s] == 0U) {
            continue;
        }
        const uint32_t log = logs[s] - 1U;
        const uint32_t hidden = (TIT_ANS_LOG_SCALE - log) >> 1U;
        uint32_t bits = (precision > hidden) ? precision - hidden : 0U;
        bits = (bits > log) ? log : bits;
        freq[s] = (1U << log) + (tit_in_read(in, bits) << (log - bits));
        sum += freq[s];
    }
    if (sum > TIT_ANS_SCALE) {
        return false;
    }
    freq[implied] = TIT_ANS_SCALE - sum;
    return true;
}

static bool read_frequencies(tit_in *in, uint32_t alphabet, uint32_t *freq) {
    if (tit_in_flag(in)) {
        const bool two = tit_in_flag(in);
        const uint32_t first = read_small(in, 3U);
        if (first >= alphabet) {
            return false;
        }
        if (!two) {
            freq[first] = TIT_ANS_SCALE;
            return true;
        }
        const uint32_t second = read_small(in, 3U);
        if (second >= alphabet || first == second) {
            return false;
        }
        freq[first] = tit_in_read(in, TIT_ANS_LOG_SCALE);
        freq[second] = TIT_ANS_SCALE - freq[first];
        return true;
    }
    if (tit_in_flag(in)) {
        const uint32_t symbols = read_small(in, 3U) + 1U;
        for (uint32_t s = 0; s < symbols && symbols <= alphabet; ++s) {
            freq[s] = TIT_ANS_SCALE / symbols + ((s < TIT_ANS_SCALE % symbols) ? 1U : 0U);
        }
        return symbols <= alphabet;
    }
    return read_frequency_list(in, alphabet, freq);
}

/*
 * Shares the states out as the format prescribes: each symbol starts in a slot of its own, and what does not fit goes
 * to slots with room, the last such symbol and the last such slot first.
 */
static void share_slots(const uint32_t *freq, uint32_t log_alphabet, tit_ans_slot *slots) {
    const uint32_t count = 1U << log_alphabet;
    const uint32_t size = TIT_ANS_SCALE >> log_alphabet;
    uint32_t left[TIT_ANS_ALPHABET];
    uint16_t roomy[TIT_ANS_ALPHABET + 1]; /* a symbol is noted before it is known where it belongs */
    uint16_t crowded[TIT_ANS_ALPHABET + 1];
    uint32_t roomy_count = 0;
    uint32_t crowded_count = 0;
    for (uint32_t s = 0; s < count; ++s) {
        left[s] = freq[s];
        crowded[crowded_count] = (uint16_t)s;
        roomy[roomy_count] = (uint16_t)s;
        crowded_count += (freq[s] > size) ? 1U : 0U;
        roomy_count += (freq[s] < size) ? 1U : 0U;
        slots[s] = (tit_ans_slot){.own = (uint8_t)size, .own_freq = (uint16_t)freq[s]};
    }
    while (crowded_count > 0U) {
        const uint32_t from = crowded[--crowded_count];
        const uint32_t to = roomy[--roomy_count];
        const uint32_t own = left[to];
        left[from] -= size - own;
        slots[to].own = (uint8_t)own;
        slots[to].other = (uint8_t)from;
        slots[to].other_freq = (uint16_t)freq[from];
        slots[to].other_first = (uint16_t)(left[from] - own);
        if (left[from] < size) {
            roomy[roomy_count++] = (uint16_t)from;
        } else if (left[from] > size) {
            crowded[crowded_count++] = (uint16_t)from;
        }
    }
}

static titellus_status read_ans_codes(tit_guard *guard, tit_in *in, tit_codes *codes) {
    const uint32_t alphabet = 1U << codes->log_alphabet;
    codes->slots = tit_guard_alloc(guard, (size_t)codes->count << codes->log_alphabet, sizeof *codes->slots);
    if (codes->slots == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t c = 0; c < codes->count; ++c) {
        uint32_t freq[TIT_ANS_ALPHABET + 1] = {0};
        if (!read_frequencies(in, alphabet, freq)) {
            return TITELLUS_DAMAGED;
        }
        tit_ans_slot *slots = codes->slots + ((size_t)c << codes->log_alphabet);
        uint32_t first = 0; /* symbol that comes at all: it has all states, or there are others */
        while (freq[first] == 0U) {
            first += 1U;
        }
        codes->lone[c] = (freq[first] == TIT_ANS_SCALE) ? (int32_t)first : -1;
        if (codes->lone[c] < 0) {
            share_slots(freq, codes->log_alphabet, slots);
            continue;
        }
        for (uint32_t s = 0; s < alphabet; ++s) { /* a reader's state stays as it is */
            slots[s] = (tit_ans_slot){
                .other = (uint8_t)codes->lone[c],
                .other_freq = TIT_ANS_SCALE,
                .other_first = (uint16_t)(s << (TIT_ANS_LOG_SCALE - codes->log_alphabet)),
            };
        }
    }
    return TITELLUS_OK;
}

static uint32_t reverse(uint32_t v, uint32_t bits) {
    uint32_t r = 0;
    for (; bits > 0U; --bits) {
        r = r << 1U | (v & 1U);
        v >>= 1U;
    }
    return r;
}

/*
 * Fills the table of a code whose lengths add up to a full one. Codes are numbered by length and then by symbol, so all
 * that share a second table follow each other, the longest one last.
 */
static uint32_t fill_table(const uint8_t *lengths, uint32_t symbols, uint32_t root, uint16_t *order,
                           tit_prefix_entry *table) {
    uint32_t first[TIT_PREFIX_MAX_BITS + 2] = {0};
    for (uint32_t s = 0; s < symbols; ++s) {
        first[lengths[s] + 1U] += (lengths[s] != 0U) ? 1U : 0U;
    }
    for (uint32_t len = 1; len <= TIT_PREFIX_MAX_BITS; ++len) {
        first[len + 1U] += first[len];
    }
    const uint32_t used = first[TIT_PREFIX_MAX_BITS + 1];
    for (uint32_t s = 0; s < symbols; ++s) {
        if (lengths[s] != 0U) {
            order[first[lengths[s]]++] = (uint16_t)s;
        }
    }
    uint32_t size = 1U << root;
    uint32_t code = 0;
    uint32_t len = 0;
    for (uint32_t i = 0; i < used; ++i, ++code) {
        const uint32_t symbol = order[i];
        code <<= lengths[symbol] - len;
        len = lengths[symbol];
        const uint32_t bits = reverse(code, len);
        if (len <= root) {
            for (uint32_t k = bits; k < 1U << root; k += 1U << len) {
                table[k] = (tit_prefix_entry){.symbol = (uint16_t)symbol, .len = (uint8_t)len};
            }
            continue;
        }
        tit_prefix_entry *link = &table[bits & ((1U << root) - 1U)];
        if ((code & ((1U << (len - root)) - 1U)) ==
            0U) { /* the first in a second table, whose last one gives its size */
            uint32_t longest = len;
            uint32_t next = code;
            uint32_t next_len = len;
            for (uint32_t j = i + 1U; j < used; ++j) {
                next = (next + 1U) << (lengths[order[j]] - next_len);
                next_len = lengths[order[j]];
                if (next >> (next_len - root) != code >> (len - root)) {
                    break;
                }
                longest = next_len;
            }
            *link = (tit_prefix_entry){.symbol = (uint16_t)size, .second_bits = (uint8_t)(longest - root)};
            size += 1U << (longest - root);
        }
        for (uint32_t k = bits >> root; k < 1U << link->second_bits; k += 1U << (len - root)) {
            table[link->symbol + k] = (tit_prefix_entry){.symbol = (uint16_t)symbol, .len = (uint8_t)(len - root)};
        }
    }
    return size;
}

/* One to four symbols are listed by number, and their code follows from how many there are. */
static bool read_short_code(tit_in *in, uint32_t alphabet, uint32_t *root, tit_prefix_entry *table) {
    static const uint8_t lengths[5][4] = {{0, 0, 0, 0}, {1, 1, 0, 0}, {1, 2, 2, 0}, {2, 2, 2, 2}, {1, 2, 3, 3}};
    static const uint8_t longest[5] = {0, 1, 2, 2, 3};
    const uint32_t count = tit_in_read(in, 2U) + 1U;
    uint32_t symbols[4] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        symbols[i] = tit_in_read(in, ceil_log2(alphabet));
        if (symbols[i] >= alphabet) {
            return false;
        }
        for (uint32_t k = 0; k < i; ++k) {
            if (symbols[k] == symbols[i]) {
                return false;
            }
        }
    }
    const uint32_t shape = (count == 4U && tit_in_flag(in)) ? 4U : count - 1U;
    for (uint32_t i = 1; i < count; ++i) { /* symbols of one length stand in order */
        for (uint32_t k = i; k > 0U && lengths[shape][k - 1U] == lengths[shape][k] && symbols[k - 1U] > symbols[k];
             --k) {
            const uint32_t swapped = symbols[k];
            symbols[k] = symbols[k - 1U];
            symbols[k - 1U] = swapped;
        }
    }
    *root = longest[shape];
    uint32_t code = 0;
    uint32_t len = 0;
    for (uint32_t i = 0; i < count; ++i, ++code) {
        code <<= lengths[shape][i] - len;
        len = lengths[shape][i];
        for (uint32_t k = reverse(code, len); k < 1U << *root; k += 1U << len) {
            table[k] = (tit_prefix_entry){.symbol = (uint16_t)symbols[i], .len = (uint8_t)len};
        }
    }
    return true;
}

/* The code that the lengths of a longer code are written in. */
static bool read_length_code(tit_in *in, uint32_t skipped, tit_prefix_entry *table) {
    static const uint8_t order[LENGTH_SYMBOLS] = {1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    static const uint8_t values[16] = {0, 4, 3, 2, 0, 4, 3, 1, 0, 4, 3, 2, 0, 4, 3, 5};
    static const uint8_t widths[6] = {2, 4, 3, 2, 2, 4};
    uint8_t lengths[LENGTH_SYMBOLS] = {0};
    int32_t room = 1 << LENGTH_BITS;
    uint32_t used = 0;
    uint32_t last = 0;
    for (uint32_t i = skipped; i < LENGTH_SYMBOLS && room > 0; ++i) {
        tit_in_fill(in);
        const uint32_t len = values[tit_in_peek(in, 4U)];
        tit_in_drop(in, widths[len]);
        lengths[order[i]] = (uint8_t)len;
        if (len != 0U) {
            room -= (1 << LENGTH_BITS) >> len;
            used += 1U;
            last = order[i];
        }
    }
    if (used == 1U) {
        for (uint32_t i = 0; i < 1U << LENGTH_BITS; ++i) {
            table[i] = (tit_prefix_entry){.symbol = (uint16_t)last};
        }
        return true;
    }
    uint16_t sorted[LENGTH_SYMBOLS];
    if (room == 0) {
        fill_table(lengths, LENGTH_SYMBOLS, LENGTH_BITS, sorted, table);
    }
    return room == 0;
}

static bool read_lengths(tit_in *in, uint32_t skipped, uint32_t alphabet, uint8_t *lengths) {
    tit_prefix_entry table[1 << LENGTH_BITS];
    if (!read_length_code(in, skipped, table)) {
        return false;
    }
    memset(lengths, 0, alphabet);
    int32_t room = FULL;
    uint32_t before = 8U;
    uint32_t run = 0; /* of the repeats right before, which are digits of one count */
    uint32_t run_kind = 0;
    for (uint32_t s = 0; s < alphabet && room > 0;) {
        tit_in_fill(in);
        const tit_prefix_entry e = table[tit_in_peek(in, LENGTH_BITS)];
        tit_in_drop(in, e.len);
        if (e.symbol < LENGTH_REPEAT) {
            lengths[s++] = (uint8_t)e.symbol;
            run = 0;
            if (e.symbol != 0U) {
                before = e.symbol;
                room -= FULL >> e.symbol;
            }
            continue;
        }
        const uint32_t digit_bits = e.symbol - LENGTH_REPEAT + 2U;
        const uint32_t had = (run_kind == e.symbol) ? run : 0U;
        run_kind = e.symbol;
        run = ((had > 0U) ? (had - 2U) << digit_bits : 0U) + tit_in_take(in, digit_bits) + 3U;
        const uint32_t more = run - had;
        if (more > alphabet - s) {
            return false;
        }
        if (e.symbol == LENGTH_REPEAT) {
            memset(lengths + s, (int)before, more);
            room -= (int32_t)(more << (TIT_PREFIX_MAX_BITS - before));
        }
        s += more;
    }
    return room == 0;
}

/* What stays the same from one prefix code to the next. */
typedef struct prefix_work {
    size_t used; /* entries */
    size_t capacity;
    uint8_t *lengths; /* of the symbols, behind their order */
    uint16_t order[]; /* for the largest alphabet */
} prefix_work;

/* Makes room behind the tables that are there. */
static titellus_status reserve_entries(tit_guard *guard, tit_codes *codes, prefix_work *work, size_t more) {
    const size_t need = work->used + more;
    if (need <= work->capacity) {
        return TITELLUS_OK;
    }
    const size_t grown = need + need / 2U;
    tit_prefix_entry *entries = tit_guard_grow(guard, codes->entries, grown, sizeof *entries);
    if (entries == NULL) {
        return tit_guard_status(guard);
    }
    codes->entries = entries;
    work->capacity = grown;
    return TITELLUS_OK;
}

static titellus_status read_prefix_table(tit_guard *guard, tit_in *in, uint32_t alphabet, tit_codes *codes, uint32_t c,
                                         prefix_work *work) {
    const uint32_t shape = (alphabet == 1U) ? 1U : tit_in_read(in, 2U);
    uint32_t root = 0;
    /* A second table of 32 places holds six symbols or more. */
    const size_t most = (shape == 1U) ? SHORT_CODE_PLACES : ((size_t)1U << TIT_ROOT_BITS) + 6U * (size_t)alphabet;
    const titellus_status status = reserve_entries(guard, codes, work, most);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_prefix_entry *table = codes->entries + work->used;
    uint32_t size = 0;
    if (alphabet == 1U) {
        table[0] = (tit_prefix_entry){0};
    } else if (shape == 1U) {
        if (!read_short_code(in, alphabet, &root, table)) {
            return TITELLUS_DAMAGED;
        }
    } else {
        if (!read_lengths(in, shape, alphabet, work->lengths)) {
            return TITELLUS_DAMAGED;
        }
        if (!tit_guard_spend(guard, alphabet)) {
            return tit_guard_status(guard);
        }
        for (uint32_t s = 0; s < alphabet; ++s) {
            root = (work->lengths[s] > root) ? work->lengths[s] : root;
        }
        root = (root > TIT_ROOT_BITS) ? TIT_ROOT_BITS : root;
        size = fill_table(work->lengths, alphabet, root, work->order, table);
    }
    codes->first_entry[c] = (uint32_t)work->used;
    codes->root_bits[c] = (uint8_t)root;
    codes->lone[c] = (root == 0U) ? table[0].symbol : -1;
    work->used += (size == 0U) ? 1U << root : size;
    return TITELLUS_OK;
}

static titellus_status read_prefix_codes(tit_guard *guard, tit_in *in, tit_codes *codes) {
    uint32_t alphabets[TIT_CODES_MAX];
    uint32_t largest = 0;
    for (uint32_t c = 0; c < codes->count; ++c) {
        alphabets[c] = read_small(in, 4U) + 1U;
        if (alphabets[c] > 1U << TIT_PREFIX_MAX_BITS) {
            return TITELLUS_DAMAGED;
        }
        largest = (alphabets[c] > largest) ? alphabets[c] : largest;
    }
    prefix_work *work =
        tit_guard_alloc(guard, 1U, sizeof *work + largest * (sizeof *work->order + sizeof *work->lengths));
    if (work == NULL) {
        return tit_guard_status(guard);
    }
    work->lengths = (uint8_t *)(work->order + largest);
    work->used = 0;
    work->capacity = 0;
    titellus_status status = TITELLUS_OK;
    for (uint32_t c = 0; c < codes->count && status == TITELLUS_OK; ++c) {
        status = read_prefix_table(guard, in, alphabets[c], codes, c, work);
    }
    tit_guard_free(guard, work);
    return status;
}

static titellus_status read_codes(tit_guard *guard, tit_in *in, uint32_t contexts, bool may_copy, tit_codes *codes);

/* The list that gives each context its code. In a coded one, numbers may count places in a list of recent codes. */
static titellus_status read_coded_map(tit_guard *guard, tit_in *in, tit_codes *codes) {
    const bool recent = tit_in_flag(in);
    const uint32_t contexts = codes->contexts + (codes->copies ? 1U : 0U);
    tit_codes inner;
    /* A list in a list has at most two entries, and one of that size may have no copies: this goes three deep. */
    titellus_status status = read_codes(guard, in, 1U, contexts > 2U, &inner);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_symbols symbols;
    status = tit_symbols_open(guard, &inner, in, 0U, contexts, false, &symbols);
    uint8_t order[TIT_CODES_MAX];
    for (uint32_t i = 0; i < TIT_CODES_MAX; ++i) {
        order[i] = (uint8_t)i;
    }
    for (uint32_t i = 0; status == TITELLUS_OK && i < contexts; ++i) {
        const uint32_t value = tit_symbols_read(&symbols, 0U, in);
        if (value >= TIT_CODES_MAX) {
            status = TITELLUS_DAMAGED;
            break;
        }
        codes->map[i] = recent ? order[value] : (uint8_t)value;
        if (recent && value != 0U) {
            memmove(order + 1, order, value);
            order[0] = codes->map[i];
        }
    }
    if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    tit_codes_close(guard, &inner);
    return status;
}

static titellus_status read_map(tit_guard *guard, tit_in *in, tit_codes *codes) {
    const uint32_t contexts = codes->contexts + (codes->copies ? 1U : 0U);
    codes->map = tit_guard_calloc(guard, contexts, 1U);
    if (codes->map == NULL || !tit_guard_spend(guard, contexts)) {
        return tit_guard_status(guard);
    }
    codes->count = 1U;
    if (contexts == 1U) {
        return TITELLUS_OK;
    }
    if (tit_in_flag(in)) {
        const uint32_t bits = tit_in_read(in, 2U);
        for (uint32_t i = 0; bits > 0U && i < contexts; ++i) {
            codes->map[i] = (uint8_t)tit_in_read(in, bits);
        }
    } else {
        const titellus_status status = read_coded_map(guard, in, codes);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    bool seen[TIT_CODES_MAX] = {false};
    uint32_t kinds = 0;
    for (uint32_t i = 0; i < contexts; ++i) {
        kinds += seen[codes->map[i]] ? 0U : 1U;
        seen[codes->map[i]] = true;
        codes->count = (codes->map[i] >= codes->count) ? codes->map[i] + 1U : codes->count;
    }
    return (kinds == codes->count) ? TITELLUS_OK : TITELLUS_DAMAGED;
}

static titellus_status read_parts(tit_guard *guard, tit_in *in, bool may_copy, tit_codes *codes) {
    static const tit_u32 first_length = {.offset = {224U, 512U, 4096U, 8U}, .bits = {0U, 0U, 0U, 15U}};
    static const tit_u32 min_length = {.offset = {3U, 4U, 5U, 9U}, .bits = {0U, 0U, 2U, 8U}};
    codes->copies = tit_in_flag(in);
    if (codes->copies) {
        codes->first_length = tit_in_read_u32(in, &first_length);
        codes->min_length = tit_in_read_u32(in, &min_length);
        if (!may_copy || !read_config(in, 8U, &codes->length_config)) {
            return TITELLUS_DAMAGED;
        }
    }
    titellus_status status = read_map(guard, in, codes);
    if (status != TITELLUS_OK) {
        return status;
    }
    codes->distance_code = codes->copies ? codes->map[codes->contexts] : 0U;
    codes->prefix = tit_in_flag(in);
    codes->log_alphabet = codes->prefix ? TIT_PREFIX_MAX_BITS : (uint8_t)(5U + tit_in_read(in, 2U));
    for (uint32_t c = 0; c < codes->count; ++c) {
        if (!read_config(in, codes->log_alphabet, &codes->configs[c])) {
            return TITELLUS_DAMAGED;
        }
    }
    status = codes->prefix ? read_prefix_codes(guard, in, codes) : read_ans_codes(guard, in, codes);
    return (status == TITELLUS_OK && tit_in_failed(in)) ? TITELLUS_DAMAGED : status;
}

static titellus_status read_codes(tit_guard *guard, tit_in *in, uint32_t contexts, bool may_copy, tit_codes *codes) {
    *codes = (tit_codes){.contexts = contexts};
    const titellus_status status = read_parts(guard, in, may_copy, codes);
    if (status != TITELLUS_OK) {
        tit_codes_close(guard, codes);
    }
    return status;
}

titellus_status tit_codes_read(tit_guard *guard, tit_in *in, uint32_t contexts, tit_codes *codes) {
    return read_codes(guard, in, contexts, true, codes);
}

void tit_codes_close(tit_guard *guard, tit_codes *codes) {
    tit_guard_free(guard, codes->map);
    tit_guard_free(guard, codes->slots);
    tit_guard_free(guard, codes->entries);
    *codes = (tit_codes){0};
}

titellus_status tit_symbols_open(tit_guard *guard, const tit_codes *codes, tit_in *in, uint32_t width, uint64_t most,
                                 bool sparse, tit_symbols *symbols) {
    *symbols = (tit_symbols){.codes = codes, .width = width};
    if (codes->copies) {
        uint32_t size = TIT_WINDOW_BLOCK;
        while (size < most && size < TIT_COPY_WINDOW) {
            size *= 2U;
        }
        const uint32_t blocks = size / TIT_WINDOW_BLOCK;
        /* A block that is used again still holds older numbers, so blocks can only be left out when none is. */
        const bool leaves_out = sparse && size >= most;
        symbols->room = (leaves_out && blocks > SPARSE_BLOCKS) ? SPARSE_BLOCKS : blocks;
        symbols->window = tit_guard_alloc(guard, (size_t)symbols->room * TIT_WINDOW_BLOCK, sizeof *symbols->window);
        symbols->places = tit_guard_calloc(guard, blocks, sizeof *symbols->places);
        if (symbols->window == NULL || symbols->places == NULL) {
            const titellus_status status = tit_guard_status(guard);
            tit_symbols_close(guard, symbols);
            return status;
        }
        symbols->guard = guard;
        symbols->mask = size - 1U;
        if (!leaves_out) {
            symbols->blocks = blocks;
            for (uint32_t i = 0; i < blocks; ++i) {
                symbols->places[i] = i + 1U;
            }
            symbols->window[symbols->mask] = 0U; /* what a copy finds in front of the first number */
        }
    }
    if (!codes->prefix) {
        symbols->state = tit_in_read(in, 32U);
    }
    return TITELLUS_OK;
}

void tit_symbols_close(tit_guard *guard, tit_symbols *symbols) {
    tit_guard_free(guard, symbols->window);
    tit_guard_free(guard, symbols->places);
    *symbols = (tit_symbols){0};
}

uint32_t tit_copy_distance(uint32_t value, uint32_t width) {
    if (width == 0U) {
        return (value < TIT_COPY_WINDOW) ? value + 1U : TIT_COPY_WINDOW;
    }
    if (value >= TIT_NEAR_DISTANCES) {
        value -= TIT_NEAR_DISTANCES;
        return (value < TIT_COPY_WINDOW) ? value + 1U : TIT_COPY_WINDOW;
    }
    const int64_t distance = near_distances[value][0] + (int64_t)width * near_distances[value][1];
    return (distance <= 1) ? 1U : (distance > TIT_COPY_WINDOW) ? TIT_COPY_WINDOW : (uint32_t)distance;
}

void tit_symbols_start_copy(tit_symbols *s, uint32_t token, tit_in *in) {
    const tit_codes *c = s->codes;
    const uint32_t length = tit_token_value(c->length_config, token - c->first_length, in);
    s->copy_left = (length > UINT32_MAX - c->min_length) ? UINT32_MAX : length + c->min_length;
    tit_in_fill(in);
    const uint32_t code = c->distance_code;
    const uint32_t value = tit_token_value(c->configs[code], tit_symbols_token(s, code, in), in);
    uint32_t distance = tit_copy_distance(value, s->width);
    if (distance > s->given) {
        distance = (s->given == 0U) ? 1U : s->given;
    }
    s->copy_from = s->given - distance;
}

void tit_symbols_begin_block(tit_symbols *s, uint32_t at) {
    const uint32_t before = at % TIT_WINDOW_BLOCK;
    if (s->blocks == s->room) {
        const uint32_t room = s->room * 2U;
        uint32_t *window = tit_guard_grow(s->guard, s->window, (size_t)room * TIT_WINDOW_BLOCK, sizeof *window);
        if (window == NULL) {
            s->places[at / TIT_WINDOW_BLOCK] = 1U; /* any place will do, since nothing of this counts */
            return;
        }
        s->window = window;
        s->room = room;
    }
    s->blocks += 1U;
    s->places[at / TIT_WINDOW_BLOCK] = s->blocks;
    memset(tit_symbols_at(s, at - before), 0, before * sizeof *s->window);
}

/* How much of a stretch of the window lies in the block that it starts in. */
static uint32_t part_in_block(uint32_t at, uint32_t count) {
    const uint32_t room = TIT_WINDOW_BLOCK - at % TIT_WINDOW_BLOCK;
    return (count < room) ? count : room;
}

/* How many zeros a list starts with. */
static uint32_t count_zeros(const uint32_t *list, uint32_t count) {
    enum { STEP = 16 };
    uint32_t i = 0;
    for (; i + STEP <= count; i += STEP) {
        uint32_t any = 0;
        for (uint32_t k = 0; k < STEP; ++k) {
            any |= list[i + k];
        }
        if (any != 0U) {
            break;
        }
    }
    while (i < count && list[i] == 0U) {
        i += 1U;
    }
    return i;
}

uint32_t tit_symbols_zeros(const tit_symbols *s, uint32_t most) {
    most = (most < s->copy_left) ? most : s->copy_left;
    /* A copy that reaches into itself repeats what lies in front of it. */
    const uint32_t distance = s->given - s->copy_from;
    const uint32_t there = (distance < most) ? distance : most;
    for (uint32_t i = 0; i < there;) {
        const uint32_t at = (s->copy_from + i) & s->mask;
        const uint32_t part = part_in_block(at, there - i);
        const bool is_there = s->places[at / TIT_WINDOW_BLOCK] != 0U;
        const uint32_t zeros = is_there ? count_zeros(tit_symbols_at(s, at), part) : part;
        i += zeros;
        if (zeros < part) {
            return i;
        }
    }
    return most;
}

void tit_symbols_skip_zeros(tit_symbols *s, uint32_t count) {
    s->copy_from += count;
    s->copy_left -= count;
    while (count > 0U) {
        const uint32_t at = s->given & s->mask;
        const uint32_t part = part_in_block(at, count);
        if (s->places[at / TIT_WINDOW_BLOCK] != 0U) {
            memset(tit_symbols_at(s, at), 0, part * sizeof *s->window);
        }
        s->given += part;
        count -= part;
    }
}
