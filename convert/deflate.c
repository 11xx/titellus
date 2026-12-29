#include "deflate.h"

#include <assert.h>
#include <string.h>

#include "prefix_code.h"

enum {
    HASH_BITS = 15,
    MIN_MATCH = 4,
    MAX_MATCH = 258,
    SURE_MATCH = 6, /* a shorter match pays only when its distance is cheap */
    CHEAP_DISTANCE = 64,
    MAX_DISTANCE = 32768,
    BLOCK_BYTES = 128 * 1024,
    BLOCK_STEPS = 16 * 1024,
    STORED_BYTES = 65535,
    SKIP_SHIFT = 2, /* the search strides on faster the longer it finds nothing */
    LITLEN_SYMBOLS = 286,
    DIST_SYMBOLS = 30,
    CODELEN_SYMBOLS = 19,
    END_OF_BLOCK = 256,
    FIRST_LENGTH = 257,
    /* Four literals must fit beside the seven bits a flush can leave in the 64-bit buffer. */
    MAX_LITLEN_BITS = 14,
    MAX_DIST_BITS = 15,
    MAX_CODELEN_BITS = 7,
    ADLER_BASE = 65521,
    ADLER_LANES = 16,
    ADLER_BLOCK = ADLER_LANES * ADLER_LANES,
    ADLER_RUN = 21 * ADLER_BLOCK, /* the most blocks whose sums fit 32 bits */
};

/* Literals copied from the input, then one match; a length of 0 ends the block. */
typedef struct lz_step {
    uint32_t literals;
    uint16_t length;
    uint16_t distance;
} lz_step;

typedef struct bit_writer {
    uint64_t bits;
    uint32_t count;
    uint8_t *out;
} bit_writer;

struct tit_deflate {
    uint32_t head[1U << HASH_BITS]; /* base + position + 1; anything up to base is from an earlier piece */
    uint32_t base;
    lz_step steps[BLOCK_STEPS];
    uint32_t litlen_freq[LITLEN_SYMBOLS];
    uint32_t dist_freq[DIST_SYMBOLS];
    tit_prefix_code litlen[LITLEN_SYMBOLS];
    tit_prefix_code dist[DIST_SYMBOLS];
    /* By match length: its code, the value of its extra bits and its symbol. */
    tit_prefix_code length_code[MAX_MATCH + 1];
    uint8_t length_extra_value[MAX_MATCH + 1];
    uint8_t length_symbol[MAX_MATCH + 1];
    uint8_t dist_symbol[512];
};

static const uint16_t length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                       2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                     33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                     1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                     6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "words are compared and packed as little endian");
static_assert(sizeof dist_base / sizeof *dist_base == DIST_SYMBOLS, "dist_base length");
static_assert(sizeof dist_extra == DIST_SYMBOLS, "dist_extra length");

size_t tit_deflate_size(void) {
    return sizeof(tit_deflate);
}

tit_deflate *tit_deflate_init(void *memory) {
    tit_deflate *d = memory;
    memset(d->head, 0, sizeof d->head);
    d->base = 0;
    memset(d->litlen_freq, 0, sizeof d->litlen_freq);
    memset(d->dist_freq, 0, sizeof d->dist_freq);
    for (size_t s = 0; s < sizeof length_extra; ++s) {
        for (size_t v = 0; v < (size_t)1U << length_extra[s] && length_base[s] + v <= MAX_MATCH; ++v) {
            d->length_symbol[length_base[s] + v] = (uint8_t)s;
            d->length_extra_value[length_base[s] + v] = (uint8_t)v;
        }
    }
    for (size_t s = 0; s < DIST_SYMBOLS; ++s) {
        for (size_t v = 0; v < (size_t)1U << dist_extra[s]; ++v) {
            size_t distance = dist_base[s] - 1U + v;
            d->dist_symbol[(distance < 256U) ? distance : 256U + (distance >> 7U)] = (uint8_t)s;
        }
    }
    return d;
}

size_t tit_deflate_bound(size_t len) {
    /* A block is stored when coding does not shrink it. That costs five bytes, for 64 KiB or more but for the last. */
    return len + (len / BLOCK_STEPS + 1U) * 8U + 64U;
}

static uint32_t distance_symbol(const tit_deflate *d, uint32_t distance) {
    uint32_t v = distance - 1U;
    return d->dist_symbol[(v < 256U) ? v : 256U + (v >> 7U)];
}

static uint32_t load32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint64_t load64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void put_bits(bit_writer *w, uint64_t value, uint32_t count) {
    w->bits |= value << w->count;
    w->count += count;
}

static void flush_bits(bit_writer *w) {
    memcpy(w->out, &w->bits, sizeof w->bits);
    w->out += w->count >> 3U;
    w->bits >>= w->count & ~7U;
    w->count &= 7U;
}

static void align_to_byte(bit_writer *w) {
    w->count = (w->count + 7U) & ~7U;
    flush_bits(w);
}

/* Every tree carries at least two codes, which all decoders accept. */
static void assign_lengths(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, tit_prefix_code *codes) {
    uint64_t leaves[LITLEN_SYMBOLS];
    uint64_t weight[LITLEN_SYMBOLS];
    uint16_t parent[2 * LITLEN_SYMBOLS];
    uint16_t depth[2 * LITLEN_SYMBOLS];
    const tit_prefix_scratch scratch = {.leaves = leaves, .weight = weight, .parent = parent, .depth = depth};
    tit_prefix_assign_lengths(freq, symbols, max_bits, codes, scratch);
    uint32_t used = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        used += (freq[s] != 0U) ? 1U : 0U;
    }
    for (uint32_t s = 0, spare = (used < 2U) ? 2U - used : 0U; used < 2U && s < symbols; ++s) {
        if (freq[s] != 0U || spare > 0U) {
            codes[s].len = 1U;
            spare -= (freq[s] == 0U) ? 1U : 0U;
        }
    }
}

typedef struct block_header {
    uint8_t symbols[LITLEN_SYMBOLS + DIST_SYMBOLS];
    uint8_t repeats[LITLEN_SYMBOLS + DIST_SYMBOLS]; /* extra value of a run symbol */
    uint32_t count;
    uint32_t litlen_count;
    uint32_t dist_count;
    uint32_t codelen_count;
    tit_prefix_code codes[CODELEN_SYMBOLS];
    uint64_t bits;
} block_header;

static const uint8_t codelen_order[CODELEN_SYMBOLS] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                       11, 4,  12, 3, 13, 2, 14, 1, 15};
static const uint8_t codelen_extra[CODELEN_SYMBOLS] = {[16] = 2, [17] = 3, [18] = 7};

/* The run-length form in which a dynamic block announces its two sets of code lengths. */
static void plan_header(const tit_deflate *d, block_header *h) {
    *h = (block_header){.litlen_count = LITLEN_SYMBOLS, .dist_count = DIST_SYMBOLS, .codelen_count = CODELEN_SYMBOLS};
    while (h->litlen_count > FIRST_LENGTH && d->litlen[h->litlen_count - 1U].len == 0U) {
        h->litlen_count -= 1U;
    }
    while (h->dist_count > 1U && d->dist[h->dist_count - 1U].len == 0U) {
        h->dist_count -= 1U;
    }
    uint8_t lengths[LITLEN_SYMBOLS + DIST_SYMBOLS];
    uint32_t total = h->litlen_count + h->dist_count;
    for (uint32_t i = 0; i < total; ++i) {
        lengths[i] = (uint8_t)((i < h->litlen_count) ? d->litlen[i].len : d->dist[i - h->litlen_count].len);
    }
    uint32_t freq[CODELEN_SYMBOLS] = {0};
    for (uint32_t i = 0; i < total;) {
        uint32_t run = 1;
        while (i + run < total && lengths[i + run] == lengths[i]) {
            run += 1U;
        }
        uint8_t symbol = lengths[i];
        uint8_t repeat = 0;
        if (symbol == 0U && run >= 3U) {
            run = (run < 138U) ? run : 138U;
            symbol = (run < 11U) ? 17U : 18U;
            repeat = (uint8_t)(run - ((run < 11U) ? 3U : 11U));
        } else if (symbol != 0U && i > 0U && lengths[i - 1U] == symbol && run >= 3U) {
            run = (run < 6U) ? run : 6U;
            symbol = 16U;
            repeat = (uint8_t)(run - 3U);
        } else {
            run = 1U;
        }
        h->symbols[h->count] = symbol;
        h->repeats[h->count++] = repeat;
        freq[symbol] += 1U;
        i += run;
    }
    assign_lengths(freq, CODELEN_SYMBOLS, MAX_CODELEN_BITS, h->codes);
    tit_prefix_assign_bits(h->codes, CODELEN_SYMBOLS);
    while (h->codelen_count > 4U && h->codes[codelen_order[h->codelen_count - 1U]].len == 0U) {
        h->codelen_count -= 1U;
    }
    h->bits = 17U + 3U * (uint64_t)h->codelen_count;
    for (uint32_t s = 0; s < CODELEN_SYMBOLS; ++s) {
        h->bits += (uint64_t)freq[s] * (h->codes[s].len + (uint32_t)codelen_extra[s]);
    }
}

static void write_header(bit_writer *w, const block_header *h, bool last) {
    put_bits(w, last ? 1U : 0U, 1U);
    put_bits(w, 2U, 2U);
    put_bits(w, h->litlen_count - FIRST_LENGTH, 5U);
    put_bits(w, h->dist_count - 1U, 5U);
    put_bits(w, h->codelen_count - 4U, 4U);
    flush_bits(w);
    for (uint32_t i = 0; i < h->codelen_count; ++i) {
        put_bits(w, h->codes[codelen_order[i]].len, 3U);
        flush_bits(w);
    }
    for (uint32_t i = 0; i < h->count; ++i) {
        uint8_t symbol = h->symbols[i];
        put_bits(w, h->codes[symbol].bits, h->codes[symbol].len);
        put_bits(w, h->repeats[i], codelen_extra[symbol]);
        flush_bits(w);
    }
}

static uint64_t coded_bits(const tit_deflate *d) {
    uint64_t bits = 0;
    for (uint32_t s = 0; s < LITLEN_SYMBOLS; ++s) {
        uint32_t extra = (s >= FIRST_LENGTH) ? length_extra[s - FIRST_LENGTH] : 0U;
        bits += (uint64_t)d->litlen_freq[s] * (d->litlen[s].len + extra);
    }
    for (uint32_t s = 0; s < DIST_SYMBOLS; ++s) {
        bits += (uint64_t)d->dist_freq[s] * (d->dist[s].len + (uint32_t)dist_extra[s]);
    }
    return bits;
}

static void write_stored(bit_writer *w, const uint8_t *data, size_t len, bool last) {
    do {
        size_t part = (len < STORED_BYTES) ? len : STORED_BYTES;
        len -= part;
        put_bits(w, (last && len == 0U) ? 1U : 0U, 3U);
        align_to_byte(w);
        put_bits(w, part | ((uint64_t)(~part & 0xFFFFU) << 16U), 32U);
        flush_bits(w);
        memcpy(w->out, data, part);
        w->out += part;
        data += part;
    } while (len > 0U);
}

static void write_steps(const tit_deflate *d, bit_writer *writer, const uint8_t *data, size_t step_count) {
    bit_writer w = *writer;
    for (size_t i = 0; i < step_count; ++i) {
        const lz_step step = d->steps[i];
        uint32_t left = step.literals;
        for (; left >= 4U; left -= 4U, data += 4) {
            for (int k = 0; k < 4; ++k) {
                put_bits(&w, d->litlen[data[k]].bits, d->litlen[data[k]].len);
            }
            flush_bits(&w);
        }
        for (; left > 0U; --left, ++data) {
            put_bits(&w, d->litlen[*data].bits, d->litlen[*data].len);
        }
        flush_bits(&w);
        if (step.length == 0U) {
            continue;
        }
        put_bits(&w, d->length_code[step.length].bits, d->length_code[step.length].len);
        put_bits(&w, d->length_extra_value[step.length], length_extra[d->length_symbol[step.length]]);
        uint32_t distance = step.distance + 1U;
        uint32_t symbol = distance_symbol(d, distance);
        put_bits(&w, d->dist[symbol].bits, d->dist[symbol].len);
        put_bits(&w, distance - dist_base[symbol], dist_extra[symbol]);
        flush_bits(&w);
        data += step.length;
    }
    put_bits(&w, d->litlen[END_OF_BLOCK].bits, d->litlen[END_OF_BLOCK].len);
    flush_bits(&w);
    *writer = w;
}

static void write_block(tit_deflate *d, bit_writer *w, const uint8_t *data, size_t len, size_t step_count, bool last) {
    d->litlen_freq[END_OF_BLOCK] = 1U;
    assign_lengths(d->litlen_freq, LITLEN_SYMBOLS, MAX_LITLEN_BITS, d->litlen);
    assign_lengths(d->dist_freq, DIST_SYMBOLS, MAX_DIST_BITS, d->dist);
    block_header header;
    plan_header(d, &header);
    if ((header.bits + coded_bits(d)) / 8U >= len) {
        write_stored(w, data, len, last);
    } else {
        tit_prefix_assign_bits(d->litlen, LITLEN_SYMBOLS);
        tit_prefix_assign_bits(d->dist, DIST_SYMBOLS);
        for (uint32_t n = 3; n <= MAX_MATCH; ++n) {
            d->length_code[n] = d->litlen[FIRST_LENGTH + d->length_symbol[n]];
        }
        write_header(w, &header, last);
        write_steps(d, w, data, step_count);
    }
    memset(d->litlen_freq, 0, sizeof d->litlen_freq);
    memset(d->dist_freq, 0, sizeof d->dist_freq);
}

static size_t match_length(const uint8_t *a, const uint8_t *b, size_t limit) {
    size_t n = 0;
    while (n + 8U <= limit) {
        uint64_t diff = load64(a + n) ^ load64(b + n);
        if (diff != 0U) {
            return n + ((size_t)__builtin_ctzll(diff) >> 3U);
        }
        n += 8U;
    }
    while (n < limit && a[n] == b[n]) {
        n += 1U;
    }
    return n;
}

static uint32_t hash4(uint32_t v) {
    return (v * 0x9E3779B1U) >> (32 - HASH_BITS);
}

static void count_literals(tit_deflate *d, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        d->litlen_freq[data[i]] += 1U;
    }
}

/*
 * Splits a match of any length into steps that never leave a remainder shorter than deflate can express. A long
 * match from the row above often crosses one flat colour, where the previous pixel is the cheaper distance.
 */
static size_t add_match(tit_deflate *d, size_t count, const uint8_t *at, size_t literals, size_t length,
                        size_t distance, size_t pixel) {
    while (length > 0U) {
        size_t part = (length <= MAX_MATCH) ? length : (length - MAX_MATCH < 3U) ? MAX_MATCH - 3U : MAX_MATCH;
        size_t from = distance;
        if (part == MAX_MATCH && distance > pixel && match_length(at, at - pixel, part) == part) {
            from = pixel;
        }
        d->steps[count++] = (lz_step){
            .literals = (uint32_t)literals,
            .length = (uint16_t)part,
            .distance = (uint16_t)(from - 1U),
        };
        d->litlen_freq[FIRST_LENGTH + d->length_symbol[part]] += 1U;
        d->dist_freq[distance_symbol(d, (uint32_t)from)] += 1U;
        literals = 0;
        length -= part;
        at += part;
    }
    return count;
}

size_t tit_deflate_encode(tit_deflate *d, const uint8_t *data, size_t len, size_t pixel, size_t stride, bool last,
                          uint8_t *out) {
    assert(len > 0U && len <= TIT_DEFLATE_MAX_INPUT);
    enum { RUN_LIMIT = MAX_MATCH * 256 };
    if (d->base > UINT32_MAX - 2U * TIT_DEFLATE_MAX_INPUT) {
        memset(d->head, 0, sizeof d->head);
        d->base = 0;
    }
    const uint32_t base = d->base;
    bit_writer w = {.out = out};
    size_t start = 0;
    size_t literal = 0;
    size_t pos = 0;
    size_t count = 0;
    size_t misses = 0;
    while (start < len) {
        size_t end = (len - start < BLOCK_BYTES) ? len : start + BLOCK_BYTES;
        while (pos < end && count + 300U < BLOCK_STEPS) {
            if (len - pos < 8U) {
                pos = end;
                break;
            }
            uint32_t here = load32(data + pos);
            uint32_t *slot = &d->head[hash4(here)];
            size_t near = (*slot > base) ? *slot - base : 0U; /* its position + 1, 0 for none */
            *slot = base + (uint32_t)pos + 1U;
            size_t limit = (end - pos < RUN_LIMIT) ? end - pos : RUN_LIMIT;
            size_t best = 0;
            size_t distance = 0;
            if (pos >= stride && stride <= MAX_DISTANCE && load32(data + pos - stride) == here) {
                best = match_length(data + pos, data + pos - stride, limit);
                distance = stride;
            }
            if (near != 0U && pos + 1U - near <= MAX_DISTANCE && load32(data + near - 1U) == here) {
                size_t n = match_length(data + pos, data + near - 1U, limit);
                if (n > best || (n == best && pos + 1U - near < distance)) {
                    best = n;
                    distance = pos + 1U - near;
                }
            }
            if (best < MIN_MATCH || (best < SURE_MATCH && distance > CHEAP_DISTANCE && distance != stride)) {
                pos += 1U + (misses++ >> SKIP_SHIFT);
                continue;
            }
            misses = 0;
            count_literals(d, data + literal, pos - literal);
            count = add_match(d, count, data + pos, pos - literal, best, distance, pixel);
            pos += best;
            literal = pos;
            if (len - pos >= 8U) {
                d->head[hash4(load32(data + pos - 2U))] = base + (uint32_t)pos - 1U;
            }
        }
        pos = (pos < end) ? pos : end;
        count_literals(d, data + literal, pos - literal);
        d->steps[count++] = (lz_step){.literals = (uint32_t)(pos - literal)};
        write_block(d, &w, data + start, pos - start, count, last && pos == len);
        start = pos;
        literal = pos;
        count = 0;
    }
    d->base += (uint32_t)len;
    if (!last) {
        write_stored(&w, data, 0U, false);
    } else {
        align_to_byte(&w);
    }
    return (size_t)(w.out - out);
}

/* Column i of a block's sixteen: how much its bytes add to the low sum, and that sum before each later row. */
typedef uint8_t adler_bytes __attribute__((vector_size(ADLER_LANES)));
typedef uint16_t adler_short __attribute__((vector_size(ADLER_LANES * 2)));
typedef uint32_t adler_long __attribute__((vector_size(ADLER_LANES * 4)));

uint32_t tit_adler32(uint32_t adler, const uint8_t *data, size_t len) {
    uint32_t low = adler & 0xFFFFU;
    uint32_t high = adler >> 16U;
    while (len >= ADLER_BLOCK) {
        size_t blocks = (len < ADLER_RUN) ? len / ADLER_BLOCK : ADLER_RUN / ADLER_BLOCK;
        len -= blocks * ADLER_BLOCK;
        high += low * (uint32_t)(blocks * ADLER_BLOCK);
        adler_long sums = {0};
        adler_long before = {0};
        for (; blocks > 0U; --blocks) {
            adler_short block_sums = {0};
            adler_short block_before = {0};
            for (int row = 0; row < ADLER_LANES; ++row, data += ADLER_LANES) {
                adler_bytes bytes;
                memcpy(&bytes, data, sizeof bytes);
                block_before += block_sums;
                block_sums += __builtin_convertvector(bytes, adler_short);
            }
            before += sums * ADLER_LANES + __builtin_convertvector(block_before, adler_long);
            sums += __builtin_convertvector(block_sums, adler_long);
        }
        for (uint32_t i = 0; i < ADLER_LANES; ++i) {
            high += before[i] * ADLER_LANES + sums[i] * (ADLER_LANES - i);
            low += sums[i];
        }
        low %= ADLER_BASE;
        high %= ADLER_BASE;
    }
    for (; len > 0U; --len) {
        low += *data++;
        high += low;
    }
    return low % ADLER_BASE | (high % ADLER_BASE) << 16U;
}

uint32_t tit_adler32_join(uint32_t first, uint32_t second, uint64_t len) {
    uint64_t low = first & 0xFFFFU;
    uint64_t high = (first >> 16U) + (second >> 16U) + (len % ADLER_BASE) * (low + ADLER_BASE - 1U);
    low += (second & 0xFFFFU) + ADLER_BASE - 1U;
    return (uint32_t)(low % ADLER_BASE) | (uint32_t)(high % ADLER_BASE) << 16U;
}
