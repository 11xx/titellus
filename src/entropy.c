#include "entropy.h"

#include "memory.h"

enum {
    CODELEN_SYMBOLS = 18,
    CODELEN_REPEAT = 16, /* repeats the last length that was not zero */
    CODELEN_ZEROS = 17,
    MAX_CODELEN_BITS = 5,
};

static const uint8_t codelen_order[CODELEN_SYMBOLS] = {1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};

bool tit_bits_reserve(tit_bits *w, size_t bytes) {
    size_t need = w->len + bytes + TIT_BITS_SLACK;
    if (need <= w->capacity) {
        return true;
    }
    size_t capacity = w->capacity + w->capacity / 2U;
    capacity = (capacity < need) ? need : capacity;
    uint8_t *grown = tit_resize(w->data, capacity);
    if (grown == NULL) {
        return false;
    }
    w->data = grown;
    w->capacity = capacity;
    return true;
}

void tit_align(tit_bits *w) {
    w->count = (w->count + 7U) & ~7U;
    tit_flush(w);
}

void tit_put_bytes(tit_bits *w, const uint8_t *from, size_t bytes) {
    size_t i = 0;
    for (; i + sizeof(uint64_t) <= bytes; i += sizeof(uint64_t)) {
        uint64_t word;
        memcpy(&word, from + i, sizeof word);
        const uint64_t moved = w->bits | word << w->count;
        memcpy(w->data + w->len, &moved, sizeof moved);
        w->len += sizeof moved;
        w->bits = word >> (63U - w->count) >> 1U;
    }
    for (; i < bytes; ++i) {
        tit_put(w, from[i], 8U);
    }
}

bool tit_put_bits(tit_bits *w, const tit_bits *more) {
    if (!tit_bits_reserve(w, more->len + TIT_BITS_SLACK)) {
        return false;
    }
    if (w->count == 0U && more->len > 0U) {
        memcpy(w->data + w->len, more->data, more->len);
        w->len += more->len;
    } else {
        tit_put_bytes(w, more->data, more->len);
    }
    tit_put(w, more->bits, more->count);
    return true;
}

void tit_put_u32(tit_bits *w, const tit_u32 *field, uint32_t value) {
    uint32_t i = 0;
    while (value < field->offset[i] || (uint64_t)value - field->offset[i] >= UINT64_C(1) << field->bits[i]) {
        i += 1U;
        assert(i < 4U);
    }
    tit_put(w, i | (uint64_t)(value - field->offset[i]) << 2U, 2U + field->bits[i]);
}

tit_code_scratch *tit_new_code_scratch(uint32_t symbols) {
    return tit_new((size_t)symbols * TIT_CODE_WORDS * sizeof(uint64_t));
}

void tit_build_short_code(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, tit_prefix_code *codes,
                          tit_code_scratch *scratch) {
    uint16_t *halves = (uint16_t *)(void *)(scratch->room + 2U * (size_t)symbols);
    const tit_prefix_scratch lent = {
        .leaves = scratch->room,
        .weight = scratch->room + symbols,
        .parent = halves,
        .depth = halves + 2U * (size_t)symbols,
    };
    tit_prefix_assign_lengths(freq, symbols, max_bits, codes, lent);
    tit_prefix_assign_bits(codes, symbols);
}

void tit_build_code(const uint32_t *freq, uint32_t symbols, tit_prefix_code *codes, tit_code_scratch *scratch) {
    assert(symbols <= TIT_ALPHABET);
    tit_build_short_code(freq, symbols, TIT_MAX_CODE_BITS, codes, scratch);
}

uint32_t tit_alphabet_size(const uint32_t *freq, uint32_t symbols) {
    while (symbols > 1U && freq[symbols - 1U] == 0U) {
        symbols -= 1U;
    }
    return symbols;
}

static uint32_t ceil_log2(uint32_t v) {
    return (v <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(v - 1U);
}

bool tit_put_uint_config(tit_bits *w, tit_uint_config c, uint32_t log_alphabet) {
    if (!tit_bits_reserve(w, 8U)) {
        return false;
    }
    tit_put(w, c.split, ceil_log2(log_alphabet + 1U));
    if (c.split != log_alphabet) {
        tit_put(w, c.msb, ceil_log2(c.split + 1U));
        tit_put(w, c.lsb, ceil_log2((uint32_t)c.split - c.msb + 1U));
    }
    return true;
}

bool tit_put_alphabet_size(tit_bits *w, uint32_t size) {
    if (!tit_bits_reserve(w, 8U)) {
        return false;
    }
    if (size == 1U) {
        tit_put(w, 0U, 1U);
        return true;
    }
    uint32_t n = 31U - (uint32_t)__builtin_clz(size - 1U);
    tit_put(w, 1U | (uint64_t)n << 1U, 5U);
    tit_put(w, (size - 1U) - (1U << n), n);
    return true;
}

typedef struct codelen_writer {
    tit_bits *out; /* NULL while counting */
    uint32_t freq[CODELEN_SYMBOLS];
    tit_prefix_code codes[CODELEN_SYMBOLS];
} codelen_writer;

static void put_codelen(codelen_writer *cw, uint32_t symbol, uint32_t extra, uint32_t extra_bits) {
    cw->freq[symbol] += 1U;
    if (cw->out != NULL) {
        tit_put(cw->out, cw->codes[symbol].bits | (uint64_t)extra << cw->codes[symbol].len,
                cw->codes[symbol].len + extra_bits);
    }
}

/* Consecutive run symbols of one kind are the digits of one count, most significant first. */
static void put_codelen_run(codelen_writer *cw, uint32_t symbol, uint32_t run) {
    uint32_t digit_bits = (symbol == CODELEN_ZEROS) ? 3U : 2U;
    uint8_t digits[16];
    uint32_t n = 0;
    for (uint32_t left = run - 3U;; --left) {
        digits[n++] = (uint8_t)(left & ((1U << digit_bits) - 1U));
        left >>= digit_bits;
        if (left == 0U) {
            break;
        }
    }
    while (n > 0U) {
        put_codelen(cw, symbol, digits[--n], digit_bits);
    }
}

static void put_codelens(codelen_writer *cw, const tit_prefix_code *codes, uint32_t alphabet) {
    uint32_t previous = 8U;
    for (uint32_t s = 0; s < alphabet;) {
        uint32_t len = codes[s].len;
        uint32_t run = 1;
        while (s + run < alphabet && codes[s + run].len == len) {
            run += 1U;
        }
        s += run;
        if (len != 0U && len != previous) {
            put_codelen(cw, len, 0U, 0U);
            previous = len;
            run -= 1U;
        }
        if (run >= 3U) {
            put_codelen_run(cw, (len == 0U) ? CODELEN_ZEROS : CODELEN_REPEAT, run);
        } else {
            for (; run > 0U; --run) {
                put_codelen(cw, len, 0U, 0U);
            }
        }
    }
}

/* Up to four symbols are listed by number. Their order gives the lengths, and one more bit where there are four. */
static void put_short_code(tit_bits *w, const tit_prefix_code *codes, const uint32_t *symbols, uint32_t used,
                           uint32_t alphabet) {
    uint32_t width = 32U - (uint32_t)__builtin_clz(alphabet - 1U);
    tit_put(w, 1U | (used - 1U) << 2U, 4U);
    uint32_t longest = 0;
    for (uint32_t len = 0; len <= 3U; ++len) {
        for (uint32_t i = 0; i < used; ++i) {
            if (codes[symbols[i]].len == len) {
                tit_put(w, symbols[i], width);
                longest = len;
            }
        }
    }
    if (used == 4U) {
        tit_put(w, longest == 3U ? 1U : 0U, 1U);
    }
}

bool tit_put_code(tit_bits *w, const uint32_t *freq, const tit_prefix_code *codes, uint32_t alphabet,
                  tit_code_scratch *scratch) {
    if (alphabet == 1U) {
        return true;
    }
    if (!tit_bits_reserve(w, 64U + (size_t)alphabet)) {
        return false;
    }
    uint32_t symbols[4];
    uint32_t used = 0;
    for (uint32_t s = 0; s < alphabet; ++s) {
        if (freq[s] != 0U) {
            if (used < 4U) {
                symbols[used] = s;
            }
            used += 1U;
        }
    }
    if (used <= 4U) {
        put_short_code(w, codes, symbols, used, alphabet);
        return true;
    }

    codelen_writer cw = {0};
    put_codelens(&cw, codes, alphabet);
    uint32_t kinds = 0;
    for (uint32_t s = 0; s < CODELEN_SYMBOLS; ++s) {
        kinds += (cw.freq[s] != 0U) ? 1U : 0U;
    }
    static const uint8_t length_bits[MAX_CODELEN_BITS + 1] = {0, 7, 3, 2, 1, 15};
    static const uint8_t length_width[MAX_CODELEN_BITS + 1] = {2, 4, 3, 2, 2, 4};
    tit_build_short_code(cw.freq, CODELEN_SYMBOLS, MAX_CODELEN_BITS, cw.codes, scratch);
    uint32_t last = CODELEN_SYMBOLS;
    while (last > 1U && cw.freq[codelen_order[last - 1U]] == 0U) {
        last -= 1U;
    }
    uint32_t skip = 0;
    if (cw.freq[codelen_order[0]] == 0U && cw.freq[codelen_order[1]] == 0U) {
        skip = (cw.freq[codelen_order[2]] == 0U) ? 3U : 2U;
    }
    tit_put(w, skip, 2U);
    /* A lone kind of length costs no bits per use but is announced with a length, and the list then runs to its end. */
    last = (kinds == 1U) ? CODELEN_SYMBOLS : last;
    for (uint32_t i = skip; i < last; ++i) {
        uint32_t s = codelen_order[i];
        uint32_t len = (kinds == 1U && cw.freq[s] != 0U) ? 3U : cw.codes[s].len;
        tit_put(w, length_bits[len], length_width[len]);
    }
    cw.out = w;
    put_codelens(&cw, codes, alphabet);
    return true;
}
