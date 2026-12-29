#include "profile_write.h"

#include "memory.h"
#include "profile.h"
#include "symbols.h"

/* Commands. */
enum {
    INSERT = 1, /* bytes as they are */
    PREDICT = 4, /* numbers without what those before them make expect */
    CURVE = 21, /* the front of a curve */
    IN_PAIRS_FROM_TWO = 5, /* numbers of two bytes, each expected on a line through the two before it */
};

enum {
    CURVE_FRONT = 12,
    CURVE_LEAST = 16, /* numbers in a curve that is worth commands of its own */
    MOST_COMMANDS = 64, /* bytes, for one curve */
};

static const tit_uint_config byte_config = {.split = 7, .msb = 2, .lsb = 0};

/* Appends a number in groups of seven bits. */
static size_t put_varint(uint8_t *to, uint64_t value) {
    size_t n = 0;
    for (; value > 127U; value >>= 7U) {
        to[n++] = (uint8_t)(value | 128U);
    }
    to[n++] = (uint8_t)value;
    return n;
}

static void put_u64(tit_bits *out, uint64_t value) {
    if (value <= 272U) {
        tit_put(out,
                (value > 16U)  ? 2U | (value - 17U) << 2U
                : (value > 0U) ? 1U | (value - 1U) << 2U
                               : 0U,
                (value > 16U)  ? 10U
                : (value > 0U) ? 6U
                               : 2U);
        return;
    }
    tit_put(out, 3U | (value & 4095U) << 2U, 14U);
    for (value >>= 12U; value > 0U; value >>= 8U) {
        tit_put(out, 1U | (value & 255U) << 1U, 9U);
    }
    tit_put(out, 0U, 1U);
}

/* A profile while it is packed. */
typedef struct packing {
    const uint8_t *profile;
    size_t size;
    tit_bits commands;
    uint8_t *data;
    size_t length; /* of the data */
} packing;

/* The numbers of a curve that starts here, or 0. */
static size_t find_curve(const packing *p, size_t at) {
    static const uint8_t front[8] = {'c', 'u', 'r', 'v'};
    const uint8_t *from = p->profile + at;
    if (p->size - at < CURVE_FRONT || memcmp(from, front, sizeof front) != 0) {
        return 0U;
    }
    const size_t count = (size_t)from[8] << 24U | (size_t)from[9] << 16U | (size_t)from[10] << 8U | from[11];
    return (count >= CURVE_LEAST && count <= (p->size - at - CURVE_FRONT) / 2U) ? count : 0U;
}

static void insert(packing *p, size_t from, size_t end) {
    if (end > from) {
        p->commands.data[p->commands.len++] = INSERT;
        p->commands.len += put_varint(p->commands.data + p->commands.len, end - from);
        memcpy(p->data + p->length, p->profile + from, end - from);
        p->length += end - from;
    }
}

/* First the upper bytes of all numbers, and then the lower ones. */
static void put_curve(packing *p, size_t from, size_t count) {
    uint8_t *commands = p->commands.data;
    commands[p->commands.len++] = PREDICT;
    commands[p->commands.len++] = IN_PAIRS_FROM_TWO;
    p->commands.len += put_varint(commands + p->commands.len, 2U * (uint64_t)count);
    uint8_t *to = p->data + p->length;
    for (size_t i = 0; i < count; ++i) {
        uint32_t before[3];
        for (uint32_t k = 0; k < 3U; ++k) {
            const uint8_t *number = p->profile + from + 2U * i - 2U * (size_t)k;
            before[k] = (uint32_t)number[0] << 8U | number[1];
        }
        const uint32_t guess = 2U * before[1] - before[2];
        to[i] = (uint8_t)((before[0] >> 8U) - (guess >> 8U));
        to[count + i] = (uint8_t)(before[0] - guess);
    }
    p->length += 2U * count;
}

/* Puts what the header has beside what is expected, and the rest with commands. False when memory runs out. */
static bool pack(packing *p) {
    uint8_t header[TIJ_PROFILE_HEADER];
    tij_profile_guess(header, p->size);
    for (size_t i = 0; i < p->size && i < TIJ_PROFILE_HEADER; ++i) {
        tij_profile_correct(header, p->profile, i);
        p->data[p->length++] = (uint8_t)(p->profile[i] - header[i]);
    }
    if (p->size <= TIJ_PROFILE_HEADER) {
        return true;
    }
    if (!tit_bits_reserve(&p->commands, MOST_COMMANDS)) {
        return false;
    }
    p->commands.data[p->commands.len++] = 0; /* no list of tags */
    size_t done = TIJ_PROFILE_HEADER;
    for (size_t at = done; at < p->size; ++at) {
        const size_t count = find_curve(p, at);
        if (count > 0U) {
            if (!tit_bits_reserve(&p->commands, MOST_COMMANDS)) {
                return false;
            }
            insert(p, done, at);
            p->commands.data[p->commands.len++] = CURVE;
            insert(p, at + CURVE_FRONT - 4U, at + CURVE_FRONT);
            put_curve(p, at + CURVE_FRONT, count);
            done = at + CURVE_FRONT + 2U * count;
            at = done - 1U;
        }
    }
    insert(p, done, p->size);
    return tit_bits_reserve(&p->commands, 1U);
}

bool tij_profile_write(const uint8_t *profile, size_t size, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    enum { FRONT = 32 };
    packing p = {.profile = profile, .size = size, .data = tit_new(size + 1U)};
    uint8_t *packed = NULL;
    size_t count = 0;
    if (p.data != NULL && pack(&p)) {
        packed = tit_new(FRONT + p.commands.len + p.length);
    }
    if (packed != NULL) {
        count = put_varint(packed, size);
        count += put_varint(packed + count, p.commands.len);
        if (p.commands.len > 0U) {
            memcpy(packed + count, p.commands.data, p.commands.len);
            count += p.commands.len;
        }
        memcpy(packed + count, p.data, p.length);
        count += p.length;
    }
    tit_drop(p.commands.data);
    tit_drop(p.data);
    tit_symbols symbols = {.counts = tit_new_zeroed(1U, sizeof *symbols.counts)};
    tit_codes codes = {0};
    bool ok = packed != NULL && symbols.counts != NULL && tit_bits_reserve(out, 32U);
    if (ok) {
        put_u64(out, count);
        ok = tit_symbols_reserve(&symbols, count);
        for (size_t i = 0; ok && i < count; ++i) {
            const uint32_t last = (i > 0U) ? packed[i - 1U] : 0U;
            const uint32_t former = (i > 1U) ? packed[i - 2U] : 0U;
            tit_push(&symbols, tij_profile_context(i, last, former), byte_config, packed[i]);
        }
    }
    const tit_stream_kind kind = {.map = codes.map, .contexts = TIJ_PROFILE_CONTEXTS, .config = byte_config};
    ok = ok && tit_group_contexts(&codes, symbols.counts, TIJ_PROFILE_CONTEXTS, false) &&
         tit_put_codes(out, pool, &codes, symbols.counts, TIJ_PROFILE_CONTEXTS, &kind, scratch) &&
         tit_put_symbols(out, &codes, &symbols);
    tit_free_codes(&codes);
    tit_drop(symbols.items);
    tit_drop(symbols.counts);
    tit_drop(packed);
    return ok;
}
