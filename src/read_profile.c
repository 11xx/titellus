#include "read_profile.h"

#include <stdlib.h>
#include <string.h>

#include "profile.h"
#include "read_codes.h"

/* The two numbers that a profile starts with: how long it is, and how many of its bytes are commands. */
typedef struct profile_front {
    uint64_t value;
    uint32_t bits;
    uint32_t numbers; /* that are complete */
    uint64_t left; /* bytes behind them */
} profile_front;

/* Takes a byte, behind which so many follow. False when a number has too many. */
static bool take_front(profile_front *f, uint32_t byte, uint64_t left) {
    if (f->bits > 56U) {
        return false;
    }
    f->value = ((f->bits == 0U) ? 0U : f->value) | (uint64_t)(byte & 127U) << f->bits;
    f->bits += 7U;
    if (byte < 128U) {
        f->numbers += 1U;
        f->bits = 0U;
        f->left = left;
    }
    return true;
}

/* to has room for all bytes, or is null. */
static titellus_status read_bytes(tit_guard *guard, tit_in *in, const tit_codes *codes, uint64_t size, uint8_t *to) {
    tit_symbols symbols;
    titellus_status status = tit_symbols_open(guard, codes, in, 0U, size, false, &symbols);
    uint32_t last = 0;
    uint32_t second_last = 0;
    profile_front front = {0};
    for (uint64_t i = 0; i < size && status == TITELLUS_OK; ++i) {
        const uint32_t context = tit_profile_context(i, last, second_last);
        second_last = last;
        last = tit_symbols_read(&symbols, context, in);
        if (last > UINT8_MAX || tit_in_failed(in)) {
            status = tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
        } else if (front.numbers < 2U && !take_front(&front, last, size - i - 1U)) {
            status = TITELLUS_DAMAGED;
        }
        if (to != NULL) {
            to[i] = (uint8_t)last;
        }
    }
    if (status == TITELLUS_OK && (!tit_symbols_ended(&symbols) || front.numbers < 2U || front.value > front.left)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    return status;
}

titellus_status tit_profile_skip(tit_guard *guard, tit_in *in, tit_coded_profile *coded) {
    const uint64_t size = tit_in_read_u64(in);
    if (tit_in_failed(in)) {
        return tit_in_fault(in);
    }
    if (size == 0U || size > TIT_MOST_PROFILE) {
        return TITELLUS_DAMAGED;
    }
    if (!tit_guard_spend(guard, size)) {
        return tit_guard_status(guard);
    }
    if (coded != NULL) {
        *coded = (tit_coded_profile){.bytes = tit_guard_alloc(guard, (size_t)size, 1U), .size = size};
        if (coded->bytes == NULL) {
            return tit_guard_status(guard);
        }
    }
    tit_codes codes;
    titellus_status status = tit_codes_read(guard, in, TIT_PROFILE_CONTEXTS, &codes);
    if (status == TITELLUS_OK) {
        status = read_bytes(guard, in, &codes, size, (coded != NULL) ? coded->bytes : NULL);
        tit_codes_close(guard, &codes);
    }
    if (status == TITELLUS_DAMAGED && tit_in_failed(in)) {
        status = tit_in_fault(in); /* zeros behind the end look like faults */
    }
    return status;
}

/* Bytes that are taken from the front. Whatever goes beyond the end is a fault that is seen later. */
typedef struct source {
    const uint8_t *at;
    const uint8_t *end;
    bool failed;
} source;

/* A profile that is put together. Bytes beyond its size are a fault too. */
typedef struct builder {
    source commands;
    source data;
    uint8_t *bytes;
    uint32_t count;
    uint32_t capacity;
    uint32_t size; /* that it will have */
    bool failed;
    bool has_no_memory;
} builder;

static uint32_t take_byte(source *s) {
    if (s->at == s->end) {
        s->failed = true;
        return 0U;
    }
    return *s->at++;
}

static uint64_t take_number(source *s) {
    uint64_t value = 0;
    for (uint32_t shift = 0; shift < 63U; shift += 7U) {
        const uint32_t byte = take_byte(s);
        value |= (uint64_t)(byte & 127U) << shift;
        if (byte < 128U) {
            return value;
        }
    }
    s->failed = true;
    return 0U;
}

/* The next bytes in one piece; null when there are not as many. */
static const uint8_t *take_bytes(source *s, uint64_t count) {
    if (count > (uint64_t)(s->end - s->at)) {
        s->failed = true;
        return NULL;
    }
    const uint8_t *from = s->at;
    s->at += count;
    return from;
}

/* Memory grows with what is there, since a few bytes can announce any size. Null after a failure. */
static uint8_t *add_room(builder *b, uint64_t count) {
    enum { FIRST = 4096 };
    if (b->failed || count > b->size - b->count) {
        b->failed = true;
        return NULL;
    }
    const uint32_t need = b->count + (uint32_t)count;
    if (need > b->capacity) {
        uint64_t capacity = (uint64_t)need + need / 2U + FIRST;
        capacity = (capacity > b->size) ? b->size : capacity;
        uint8_t *grown = realloc(b->bytes, (size_t)capacity);
        if (grown == NULL) {
            b->failed = true;
            b->has_no_memory = true;
            return NULL;
        }
        b->bytes = grown;
        b->capacity = (uint32_t)capacity;
    }
    uint8_t *to = b->bytes + b->count;
    b->count = need;
    return to;
}

static void add_bytes(builder *b, const void *bytes, uint64_t count) {
    uint8_t *to = (bytes != NULL) ? add_room(b, count) : NULL;
    if (to != NULL && count > 0U) {
        memcpy(to, bytes, (size_t)count);
    }
}

static void add_u32(builder *b, uint64_t value) {
    const uint8_t bytes[4] = {(uint8_t)(value >> 24U), (uint8_t)(value >> 16U), (uint8_t)(value >> 8U), (uint8_t)value};
    b->failed = b->failed || value > UINT32_MAX;
    add_bytes(b, bytes, sizeof bytes);
}

/* An entry in the list of parts: a name of four letters, where the part begins, and its size. */
static void add_entry(builder *b, const void *name, uint64_t start, uint64_t size) {
    add_bytes(b, name, 4U);
    add_u32(b, start);
    add_u32(b, size);
}

static bool is_one_of(const uint8_t *name, const char (*names)[5], uint32_t count) {
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        found = found || memcmp(name, names[i], 4U) == 0;
    }
    return found;
}

/* The list of parts, whose entries follow from each other in most profiles. */
static void add_parts(builder *b) {
    static const char names[][5] = {"cprt", "wtpt", "bkpt", "rXYZ", "gXYZ", "bXYZ", "kXYZ", "rTRC", "gTRC",
                                    "bTRC", "kTRC", "chad", "desc", "chrm", "dmnd", "dmdd", "lumi"};
    static const char points[][5] = {"rXYZ", "gXYZ", "bXYZ", "kXYZ", "wtpt", "bkpt", "lumi"};
    enum {
        OWN_NAME = 1,
        THREE_CURVES,
        THREE_POINTS,
        FIRST_NAME,
        NAMES = sizeof names / sizeof *names,
        POINTS = sizeof points / sizeof *points,
        POINT_SIZE = 20,
        ENTRY = 12,
        HAS_START = 64,
        HAS_SIZE = 128,
    };
    uint64_t count = take_number(&b->commands);
    if (count == 0U || b->commands.failed) {
        return;
    }
    count -= 1U;
    add_u32(b, count);
    uint64_t start = TIT_PROFILE_HEADER + (count & UINT32_MAX) * ENTRY;
    uint64_t size = 0;
    while (!b->failed && !b->commands.failed && !b->data.failed && b->commands.at < b->commands.end) {
        const uint32_t command = take_byte(&b->commands);
        const uint32_t kind = command & 63U;
        if (kind == 0U) {
            return;
        }
        if (kind >= FIRST_NAME + NAMES) {
            b->failed = true;
            return;
        }
        const uint8_t *name = (kind == OWN_NAME)       ? take_bytes(&b->data, 4U)
                              : (kind == THREE_CURVES) ? (const uint8_t *)"rTRC"
                              : (kind == THREE_POINTS) ? (const uint8_t *)"rXYZ"
                                                       : (const uint8_t *)names[kind - FIRST_NAME];
        if (name == NULL) {
            return;
        }
        start = ((command & HAS_START) != 0U) ? take_number(&b->commands) : start + size;
        size = is_one_of(name, points, POINTS) ? POINT_SIZE : size;
        size = ((command & HAS_SIZE) != 0U) ? take_number(&b->commands) : size;
        if (start > UINT32_MAX || size > UINT32_MAX) {
            b->failed = true;
            return;
        }
        add_entry(b, name, start, size);
        if (kind == THREE_CURVES) {
            add_entry(b, "gTRC", start, size);
            add_entry(b, "bTRC", start, size);
        } else if (kind == THREE_POINTS) {
            add_entry(b, "gXYZ", start + size, size);
            add_entry(b, "bXYZ", start + 2U * size, size);
        }
    }
}

/* Bytes of numbers that are so many bytes wide stand sorted by their place in these. */
static void add_shuffled(builder *b, const uint8_t *from, uint64_t count, uint32_t width) {
    uint8_t *to = (from != NULL) ? add_room(b, count) : NULL;
    const uint64_t rows = (count + width - 1U) / width;
    for (uint64_t i = 0, column = 0, at = 0; to != NULL && i < count; ++i) {
        to[i] = from[at];
        at += rows;
        if (at >= count) {
            column += 1U;
            at = column;
        }
    }
}

static uint32_t number_at(const uint8_t *from, uint32_t width) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < width; ++i) {
        value = value << 8U | from[i];
    }
    return value;
}

/* Numbers that go on as those at even distances before them did. What is stored is how far each byte is from that. */
static void add_guessed(builder *b) {
    const uint32_t flags = take_byte(&b->commands);
    const uint32_t width = (flags & 3U) + 1U;
    const uint32_t order = flags >> 2U & 3U;
    const uint64_t stride = ((flags & 16U) != 0U) ? take_number(&b->commands) : width;
    const uint64_t count = take_number(&b->commands);
    if (b->commands.failed || width == 3U || order == 3U || stride < width || b->count == 0U ||
        (b->count - 1U) / 4U < stride) {
        b->failed = true;
        return;
    }
    const uint32_t start = b->count;
    add_shuffled(b, take_bytes(&b->data, count), count, width);
    if (b->failed || b->data.failed) {
        return;
    }
    for (uint32_t i = 0; i < (uint32_t)count; ++i) {
        const uint8_t *number = b->bytes + start + i / width * width;
        const uint32_t first = number_at(number - stride, width);
        const uint32_t second = number_at(number - 2U * stride, width);
        const uint32_t third = number_at(number - 3U * stride, width);
        const uint32_t guess = (order == 0U)   ? first
                               : (order == 1U) ? 2U * first - second
                                               : 3U * first - 3U * second + third;
        b->bytes[start + i] = (uint8_t)(b->bytes[start + i] + (guess >> (8U * (width - 1U - i % width))));
    }
}

static void add_content(builder *b) {
    static const char types[][5] = {"XYZ ", "desc", "text", "mluc", "para", "curv", "sf32", "gbd "};
    static const uint8_t zeros[4] = {0};
    enum {
        INSERT = 1,
        SHUFFLE_TWO,
        SHUFFLE_FOUR,
        GUESS,
        POINT = 10,
        FIRST_TYPE = 16,
        TYPES = sizeof types / sizeof *types,
        POINT_BYTES = 12,
    };
    while (!b->failed && !b->commands.failed && !b->data.failed && b->commands.at < b->commands.end) {
        const uint32_t command = take_byte(&b->commands);
        if (command == INSERT || command == SHUFFLE_TWO || command == SHUFFLE_FOUR) {
            const uint64_t count = take_number(&b->commands);
            add_shuffled(b, take_bytes(&b->data, count), count,
                         (command == INSERT)        ? 1U
                         : (command == SHUFFLE_TWO) ? 2U
                                                    : 4U);
        } else if (command == GUESS) {
            add_guessed(b);
        } else if (command == POINT) {
            add_bytes(b, types[0], 4U);
            add_bytes(b, zeros, sizeof zeros);
            add_bytes(b, take_bytes(&b->data, POINT_BYTES), POINT_BYTES);
        } else if (command >= FIRST_TYPE && command < FIRST_TYPE + TYPES) {
            add_bytes(b, types[command - FIRST_TYPE], 4U);
            add_bytes(b, zeros, sizeof zeros);
        } else {
            b->failed = true;
        }
    }
}

titellus_status tit_profile_decode(tit_guard *guard, const tit_coded_profile *coded, uint8_t **profile, size_t *size) {
    source all = {.at = coded->bytes, .end = coded->bytes + coded->size};
    const uint64_t whole = take_number(&all);
    const uint64_t command_size = take_number(&all);
    const uint8_t *commands = take_bytes(&all, command_size);
    if (all.failed || whole > TIT_MOST_PROFILE || whole == 0U) {
        return TITELLUS_DAMAGED;
    }
    if (!tit_guard_spend(guard, whole)) {
        return tit_guard_status(guard);
    }
    builder b = {
        .commands = {.at = commands, .end = commands + command_size},
        .data = all,
        .size = (uint32_t)whole,
    };
    for (uint32_t i = 0; i < TIT_PROFILE_HEADER && b.count < b.size && !b.failed; ++i) {
        const uint32_t byte = take_byte(&b.data);
        const uint8_t guess = tit_guess_profile_byte(b.bytes, i, b.size);
        const uint8_t sum = (uint8_t)(byte + guess);
        add_bytes(&b, &sum, 1U);
    }
    if (b.count < b.size) {
        add_parts(&b);
        add_content(&b);
    }
    const bool is_whole = !b.failed && !b.commands.failed && !b.data.failed && b.count == b.size &&
                          b.commands.at == b.commands.end && b.data.at == b.data.end;
    if (!is_whole) {
        free(b.bytes);
        return b.has_no_memory ? TITELLUS_NO_MEMORY : TITELLUS_DAMAGED;
    }
    *profile = b.bytes;
    *size = b.count;
    return TITELLUS_OK;
}
