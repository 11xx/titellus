#include "profile.h"

#include "memory.h"
#include "symbols.h"

enum {
    INSERT = 1, /* the command that copies bytes */
    GUESS = 4, /* the one for numbers that go on as those before them did, */
    PAIRS_ON_A_LINE = 1 | 1 << 2, /* here of two bytes each, and as far from the last one as that from its last */
    MOST_CURVES = 8, /* that are looked for */
    COMMAND_BYTES = 7, /* at most, for either of the two */
    FRONT_BYTES = 16 + (2 * MOST_CURVES + 1) * COMMAND_BYTES, /* at most, before the header of the profile */
    LEAST_SIZE = TIT_PROFILE_HEADER + 4, /* with the number of its parts */
};

static bool is_letter(uint32_t byte) {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
}

static bool is_digit(uint32_t byte) {
    return (byte >= '0' && byte <= '9') || byte == '.' || byte == ',';
}

/* What the last byte says about the next one, */
static uint32_t kind_of_last(uint32_t byte) {
    if (is_letter(byte)) {
        return 0U;
    }
    if (is_digit(byte)) {
        return 1U;
    }
    if (byte < 16U) {
        return (byte < 2U) ? 2U + byte : 4U;
    }
    return (byte == 255U) ? 6U : (byte > 240U) ? 5U : 7U;
}

/* and the one before that. */
static uint32_t kind_of_second_last(uint32_t byte) {
    if (is_letter(byte)) {
        return 0U;
    }
    if (is_digit(byte)) {
        return 1U;
    }
    return (byte < 16U) ? 2U : (byte > 240U) ? 3U : 4U;
}

uint32_t tit_profile_context(uint64_t place, uint32_t last, uint32_t second_last) {
    return (place > TIT_PROFILE_HEADER) ? 1U + kind_of_last(last) + 8U * kind_of_second_last(second_last) : 0U;
}

/* The rest of the signature of a platform that began with these letters. */
static uint8_t guess_platform(const uint8_t *before, uint32_t place) {
    static const char *const names[] = {"APPL", "MSFT", "SGI ", "SUNW"};
    enum { PLATFORM = 40 };
    for (uint32_t i = 0; i < sizeof names / sizeof *names; ++i) {
        /* Two names begin with an S, which says nothing yet. */
        const uint32_t known = (names[i][0] == 'S') ? 2U : 1U;
        if (place - PLATFORM >= known && memcmp(before + PLATFORM, names[i], known) == 0) {
            return (uint8_t)names[i][place - PLATFORM];
        }
    }
    return 0U;
}

uint8_t tit_guess_profile_byte(const uint8_t *before, uint32_t place, uint32_t size) {
    static const uint8_t usual[TIT_PROFILE_HEADER] = {
        [8] = 4U,   [12] = 'm',  [13] = 'n',  [14] = 't', [15] = 'r',  [16] = 'R', [17] = 'G', [18] = 'B',
        [19] = ' ', [20] = 'X',  [21] = 'Y',  [22] = 'Z', [23] = ' ',  [36] = 'a', [37] = 'c', [38] = 's',
        [39] = 'p', [70] = 246U, [71] = 214U, [73] = 1U,  [78] = 211U, [79] = 45U,
    };
    if (place < 4U) {
        return (uint8_t)(size >> (8U * (3U - place)));
    }
    if (place > 40U && place < 44U) {
        return guess_platform(before, place);
    }
    return (place >= 80U && place < 84U) ? before[place - 76U] : usual[place]; /* its maker is its program's */
}

bool tit_is_profile(const uint8_t *bytes, size_t size, bool is_grey) {
    if (size < LEAST_SIZE || size > TIT_MOST_PROFILE / 2) {
        return false;
    }
    const uint32_t own = (uint32_t)bytes[0] << 24U | (uint32_t)bytes[1] << 16U | (uint32_t)bytes[2] << 8U | bytes[3];
    return own == size && memcmp(bytes + 36, "acsp", 4U) == 0 && memcmp(bytes + 16, is_grey ? "GRAY" : "RGB ", 4U) == 0;
}

static size_t put_number(uint8_t *to, uint64_t value) {
    size_t count = 0;
    for (; value > 127U; value >>= 7U) {
        to[count++] = (uint8_t)(value | 128U);
    }
    to[count++] = (uint8_t)value;
    return count;
}

static uint32_t pair_at(const uint8_t *bytes) {
    return (uint32_t)bytes[0] << 8U | bytes[1];
}

/* How many bytes the table of a curve has that begins behind these twelve; 0 when there is none worth a command. */
static size_t curve_size(const uint8_t *bytes, size_t left) {
    enum { FRONT = 12, LEAST = 16 };
    static const uint8_t name[8] = {'c', 'u', 'r', 'v'};
    if (left < FRONT || memcmp(bytes, name, sizeof name) != 0) {
        return 0U;
    }
    const uint64_t size = 2U * ((uint64_t)pair_at(bytes + 8) << 16U | pair_at(bytes + 10));
    return (size >= LEAST && size <= left - FRONT) ? (size_t)size : 0U;
}

/* How far each number of a curve is from where the two before it lead: all first bytes, then all second ones. */
static void take_steps(const uint8_t *bytes, size_t size, uint8_t *to) {
    for (size_t i = 0; i < size; i += 2U) {
        const uint8_t *at = bytes + i;
        const uint32_t guess = 2U * pair_at(at - 2) - pair_at(at - 4);
        to[i / 2U] = (uint8_t)(at[0] - (guess >> 8U));
        to[size / 2U + i / 2U] = (uint8_t)(at[1] - guess);
    }
}

/*
 * Turns a profile into the form in which it is coded: commands, and then the bytes that they use. All is copied but the
 * header and the tables of curves, of which only what was not to be expected is left. Returns where the form begins.
 */
static uint8_t *transform(const uint8_t *bytes, size_t size, uint8_t *to, size_t *count) {
    uint8_t commands[FRONT_BYTES];
    size_t command_size = 0;
    uint8_t *data = to + FRONT_BYTES;
    for (uint32_t i = 0; i < TIT_PROFILE_HEADER; ++i) {
        data[i] = (uint8_t)(bytes[i] - tit_guess_profile_byte(bytes, i, (uint32_t)size));
    }
    memcpy(data + TIT_PROFILE_HEADER, bytes + TIT_PROFILE_HEADER, size - TIT_PROFILE_HEADER);
    commands[command_size++] = 0U; /* no list of parts */
    size_t done = TIT_PROFILE_HEADER;
    uint32_t curves = 0;
    for (size_t at = done; at < size && curves < MOST_CURVES; at += 4U) {
        const size_t table = curve_size(bytes + at, size - at);
        if (table > 0U) {
            const size_t start = at + 12U;
            commands[command_size++] = INSERT;
            command_size += put_number(commands + command_size, start - done);
            commands[command_size++] = GUESS;
            commands[command_size++] = PAIRS_ON_A_LINE;
            command_size += put_number(commands + command_size, table);
            take_steps(bytes + start, table, data + start);
            done = start + table;
            at = (done + 3U) / 4U * 4U - 4U;
            curves += 1U;
        }
    }
    if (done < size) {
        commands[command_size++] = INSERT;
        command_size += put_number(commands + command_size, size - done);
    }
    uint8_t front[16];
    size_t front_size = put_number(front, size);
    front_size += put_number(front + front_size, command_size);
    uint8_t *start = data - command_size - front_size;
    memcpy(start, front, front_size);
    memcpy(start + front_size, commands, command_size);
    *count = front_size + command_size + size;
    return start;
}

static void put_u64(tit_bits *out, uint64_t value) {
    if (value < 17U) {
        tit_put(out, (value == 0U) ? 0U : 1U, 2U);
        tit_put(out, (value == 0U) ? 0U : value - 1U, (value == 0U) ? 0U : 4U);
        return;
    }
    if (value < 273U) {
        tit_put(out, 2U, 2U);
        tit_put(out, value - 17U, 8U);
        return;
    }
    tit_put(out, 3U, 2U);
    tit_put(out, value & 0xFFFU, 12U);
    for (value >>= 12U; value != 0U; value >>= 8U) { /* a profile is too short for the last step to differ */
        tit_put(out, 1U, 1U);
        tit_put(out, value & 0xFFU, 8U);
    }
    tit_put(out, 0U, 1U);
}

bool tit_put_profile(tit_bits *out, tit_pool *pool, const uint8_t *bytes, size_t size) {
    uint8_t *room = tit_new(size + FRONT_BYTES);
    tit_counts *counts = tit_new_zeroed(1U, sizeof *counts);
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_symbols symbols = {.counts = counts};
    tit_codes codes = {0};
    bool ok = room != NULL && counts != NULL && scratch != NULL;
    size_t count = 0;
    const uint8_t *coded = ok ? transform(bytes, size, room, &count) : NULL;
    ok = ok && tit_symbols_reserve(&symbols, count) && tit_bits_reserve(out, 32U);
    if (ok) {
        put_u64(out, count);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t context =
                tit_profile_context(i, (i > 0U) ? coded[i - 1U] : 0U, (i > 1U) ? coded[i - 2U] : 0U);
            tit_push(&symbols, context, tit_length_config, coded[i]);
        }
        const tit_stream_kind kind = {.map = codes.map, .contexts = TIT_PROFILE_CONTEXTS, .config = tit_length_config};
        ok = tit_group_contexts(&codes, counts, TIT_PROFILE_CONTEXTS, false) &&
             tit_put_codes(out, pool, &codes, counts, TIT_PROFILE_CONTEXTS, &kind, scratch) &&
             tit_put_symbols(out, &codes, &symbols);
    }
    tit_free_codes(&codes);
    tit_drop(symbols.items);
    tit_drop(scratch);
    tit_drop(counts);
    tit_drop(room);
    return ok;
}
