#include "profile_write.h"

#include "memory.h"
#include "profile.h"
#include "symbols.h"

enum { INSERT = 1 }; /* the command for bytes as they are */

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

/* Packs a profile: its size, the commands, and what the header has beside what is expected, with the rest behind it. */
static size_t pack(const uint8_t *profile, size_t size, uint8_t *to) {
    uint8_t commands[16];
    size_t length = 0;
    commands[length++] = 0; /* no list of tags */
    if (size > TIJ_PROFILE_HEADER) {
        commands[length++] = INSERT;
        length += put_varint(commands + length, size - TIJ_PROFILE_HEADER);
    } else {
        length = 0;
    }
    size_t at = put_varint(to, size);
    at += put_varint(to + at, length);
    memcpy(to + at, commands, length);
    at += length;
    uint8_t header[TIJ_PROFILE_HEADER];
    tij_profile_guess(header, size);
    for (size_t i = 0; i < size && i < TIJ_PROFILE_HEADER; ++i) {
        tij_profile_correct(header, profile, i);
        to[at++] = (uint8_t)(profile[i] - header[i]);
    }
    if (size > TIJ_PROFILE_HEADER) {
        memcpy(to + at, profile + TIJ_PROFILE_HEADER, size - TIJ_PROFILE_HEADER);
        at += size - TIJ_PROFILE_HEADER;
    }
    return at;
}

bool tij_profile_write(const uint8_t *profile, size_t size, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch) {
    uint8_t *packed = tit_new(size + 64U);
    tit_symbols symbols = {.counts = tit_new_zeroed(1U, sizeof *symbols.counts)};
    tit_codes codes = {0};
    bool ok = packed != NULL && symbols.counts != NULL && tit_bits_reserve(out, 32U);
    if (ok) {
        const size_t count = pack(profile, size, packed);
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
