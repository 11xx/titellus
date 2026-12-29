#include "profile_read.h"

#include <string.h>

#include "profile.h"
#include "read_codes.h"

enum {
    MOST_SIZE = 1 << 28,
    TAG_BYTES = 12, /* of an entry in the list of tags */
    KNOWN_TAGS = 17,
    KNOWN_KINDS = 8,
};

/* Commands of the list of tags, in the lowest six bits, and what they say beside. */
enum {
    TAG_END = 0,
    TAG_UNKNOWN = 1, /* its name follows */
    TAG_CURVES = 2, /* one for each colour at the same place */
    TAG_COLOURS = 3, /* one behind the other */
    TAG_KNOWN = 4, /* the first of those in the table */
    HAS_START = 64,
    HAS_SIZE = 128,
};

/* Commands for the rest. */
enum {
    INSERT = 1,
    INSERT_PAIRS = 2,
    INSERT_FOURS = 3,
    PREDICT = 4,
    INSERT_POINT = 10,
    KIND = 16, /* the first of those in the table */
};

static const char known_tags[KNOWN_TAGS][5] = {
    "cprt", "wtpt", "bkpt", "rXYZ", "gXYZ", "bXYZ", "kXYZ", "rTRC", "gTRC",
    "bTRC", "kTRC", "chad", "desc", "chrm", "dmnd", "dmdd", "lumi",
};

static const char known_kinds[KNOWN_KINDS][5] = {"XYZ ", "desc", "text", "mluc", "para", "curv", "sf32", "gbd "};

typedef struct unpacker {
    const uint8_t *commands;
    const uint8_t *commands_end;
    const uint8_t *data;
    const uint8_t *data_end;
    uint8_t *out;
    size_t size;
    size_t whole; /* what the size has to become */
} unpacker;

/* Reads a number in groups of seven bits; false when it does not end. */
static bool read_varint(const uint8_t **at, const uint8_t *end, uint64_t *value) {
    uint64_t v = 0;
    for (uint32_t shift = 0; shift < 63U && *at < end; shift += 7U) {
        const uint8_t byte = *(*at)++;
        v |= (uint64_t)(byte & 127U) << shift;
        if (byte < 128U) {
            *value = v;
            return true;
        }
    }
    return false;
}

static bool put(unpacker *u, const void *bytes, size_t size) {
    if (size > u->whole - u->size) {
        return false;
    }
    memcpy(u->out + u->size, bytes, size);
    u->size += size;
    return true;
}

static bool put_number(unpacker *u, uint64_t value) {
    const uint8_t bytes[4] = {(uint8_t)(value >> 24U), (uint8_t)(value >> 16U), (uint8_t)(value >> 8U), (uint8_t)value};
    return put(u, bytes, sizeof bytes);
}

/* Takes bytes from the data. */
static bool take(unpacker *u, uint64_t size, const uint8_t **bytes) {
    if (size > (size_t)(u->data_end - u->data)) {
        return false;
    }
    *bytes = u->data;
    u->data += size;
    return true;
}

static bool put_tag(unpacker *u, const char *name, uint64_t start, uint64_t size) {
    return put(u, name, 4U) && put_number(u, start) && put_number(u, size);
}

/* Whether what a tag names is a point, which takes 20 bytes. */
static bool is_point(const char *name) {
    static const char points[7][5] = {"rXYZ", "gXYZ", "bXYZ", "kXYZ", "wtpt", "bkpt", "lumi"};
    for (uint32_t i = 0; i < 7U; ++i) {
        if (memcmp(points[i], name, 4) == 0) {
            return true;
        }
    }
    return false;
}

static bool read_tags(unpacker *u) {
    uint64_t count;
    if (!read_varint(&u->commands, u->commands_end, &count)) {
        return false;
    }
    if (count == 0U) {
        return true;
    }
    count -= 1U;
    if (count > UINT32_MAX || !put_number(u, count)) {
        return false;
    }
    uint64_t start = TIJ_PROFILE_HEADER + count * TAG_BYTES;
    uint64_t size = 0;
    while (u->commands < u->commands_end) {
        const uint32_t command = *u->commands++;
        const uint32_t tag = command & 63U;
        if (tag == TAG_END) {
            break;
        }
        char name[4];
        if (tag == TAG_UNKNOWN) {
            const uint8_t *bytes;
            if (!take(u, 4U, &bytes)) {
                return false;
            }
            memcpy(name, bytes, 4);
        } else if (tag < TAG_KNOWN) {
            memcpy(name, (tag == TAG_CURVES) ? "rTRC" : "rXYZ", 4);
        } else if (tag - TAG_KNOWN < KNOWN_TAGS) {
            memcpy(name, known_tags[tag - TAG_KNOWN], 4);
        } else {
            return false;
        }
        start += size;
        size = is_point(name) ? 20U : size;
        if (((command & HAS_START) != 0U && !read_varint(&u->commands, u->commands_end, &start)) ||
            ((command & HAS_SIZE) != 0U && !read_varint(&u->commands, u->commands_end, &size)) || start > UINT32_MAX ||
            size > UINT32_MAX || !put_tag(u, name, start, size)) {
            return false;
        }
        if (tag == TAG_CURVES && (!put_tag(u, "gTRC", start, size) || !put_tag(u, "bTRC", start, size))) {
            return false;
        }
        if (tag == TAG_COLOURS &&
            (!put_tag(u, "gXYZ", start + size, size) || !put_tag(u, "bXYZ", start + 2U * size, size))) {
            return false;
        }
    }
    return true;
}

/* Puts bytes that come sorted by their places in numbers of this width: all first ones, then all second ones. */
static bool put_sorted(unpacker *u, const uint8_t *from, size_t size, uint32_t width) {
    if (size > u->whole - u->size) {
        return false;
    }
    const size_t rows = size / width + ((size % width != 0U) ? 1U : 0U);
    size_t row = 0;
    size_t at = 0;
    for (size_t i = 0; i < size; ++i) {
        u->out[u->size + i] = from[at];
        at += rows;
        if (at >= size) {
            at = ++row;
        }
    }
    u->size += size;
    return true;
}

/* The number of this width that ends width bytes behind this place. */
static uint32_t number_at(const uint8_t *p, uint32_t width) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < width; ++i) {
        value = value << 8U | p[i];
    }
    return value;
}

/* Adds numbers to what those before them make expect. */
static bool put_predicted(unpacker *u) {
    if (u->commands == u->commands_end) {
        return false;
    }
    const uint32_t flags = *u->commands++;
    const uint32_t width = (flags & 3U) + 1U;
    const uint32_t order = flags >> 2U & 3U;
    uint64_t stride = width;
    uint64_t size;
    if (width == 3U || order == 3U ||
        ((flags & 16U) != 0U && (!read_varint(&u->commands, u->commands_end, &stride) || stride < width)) ||
        stride >= (u->size + 3U) / 4U || !read_varint(&u->commands, u->commands_end, &size)) {
        return false;
    }
    const uint8_t *from;
    const size_t start = u->size;
    if (!take(u, size, &from) || !put_sorted(u, from, (size_t)size, width)) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        const uint8_t *place = u->out + start + i / width * width;
        const uint32_t a = number_at(place - stride, width);
        const uint32_t b = number_at(place - 2U * stride, width);
        const uint32_t c = number_at(place - 3U * stride, width);
        const uint32_t guess = (order == 0U) ? a : (order == 1U) ? 2U * a - b : 3U * a - 3U * b + c;
        const uint32_t shift = 8U * (width - 1U - (uint32_t)(i % width));
        u->out[start + i] = (uint8_t)(u->out[start + i] + (guess >> shift));
    }
    return true;
}

static bool read_command(unpacker *u) {
    const uint32_t command = *u->commands++;
    const uint8_t *from;
    uint64_t size;
    if (command >= INSERT && command <= INSERT_FOURS) {
        if (!read_varint(&u->commands, u->commands_end, &size) || !take(u, size, &from)) {
            return false;
        }
        return (command == INSERT) ? put(u, from, (size_t)size)
                                   : put_sorted(u, from, (size_t)size, (command == INSERT_PAIRS) ? 2U : 4U);
    }
    if (command == PREDICT) {
        return put_predicted(u);
    }
    if (command == INSERT_POINT) {
        return put(u, "XYZ \0\0\0\0", 8U) && take(u, 12U, &from) && put(u, from, 12U);
    }
    return command >= KIND && command < KIND + KNOWN_KINDS && put(u, known_kinds[command - KIND], 4U) &&
           put_number(u, 0U);
}

static bool unpack(unpacker *u) {
    uint8_t header[TIJ_PROFILE_HEADER];
    tij_profile_guess(header, u->whole);
    for (size_t i = 0; i < TIJ_PROFILE_HEADER && i < u->whole; ++i) {
        const uint8_t *byte;
        if (!take(u, 1U, &byte)) {
            return false;
        }
        tij_profile_correct(header, u->out, i);
        u->out[u->size++] = (uint8_t)(*byte + header[i]);
    }
    if (u->whole > TIJ_PROFILE_HEADER && !read_tags(u)) {
        return false;
    }
    while (u->commands < u->commands_end) {
        if (!read_command(u)) {
            return false;
        }
    }
    return u->size == u->whole && u->data == u->data_end;
}

static titellus_status read_packed(tit_guard *guard, tit_in *in, uint8_t *packed, size_t size) {
    tit_codes codes;
    tit_symbols symbols;
    titellus_status status = tit_codes_read(guard, in, TIJ_PROFILE_CONTEXTS, &codes);
    if (status != TITELLUS_OK) {
        return status;
    }
    status = tit_symbols_open(guard, &codes, in, 0U, size, false, &symbols);
    uint32_t last = 0;
    uint32_t former = 0;
    for (size_t i = 0; i < size && status == TITELLUS_OK; ++i) {
        const uint32_t byte = tit_symbols_read(&symbols, tij_profile_context(i, last, former), in);
        if (byte > UINT8_MAX || tit_in_failed(in)) {
            status = tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
        }
        former = last;
        last = byte & 255U;
        packed[i] = (uint8_t)last;
    }
    if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    tit_codes_close(guard, &codes);
    return status;
}

titellus_status tij_profile_read(tit_guard *guard, tit_in *in, uint8_t **profile, size_t *size) {
    const uint64_t count = tit_in_read_u64(in);
    if (tit_in_failed(in) || count == 0U || count > MOST_SIZE) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
    }
    uint8_t *packed = tit_guard_alloc(guard, (size_t)count, 1U);
    if (packed == NULL) {
        return tit_guard_status(guard);
    }
    titellus_status status = read_packed(guard, in, packed, (size_t)count);
    const uint8_t *at = packed;
    const uint8_t *end = packed + count;
    uint64_t whole = 0;
    uint64_t commands = 0;
    if (status == TITELLUS_OK && (!read_varint(&at, end, &whole) || !read_varint(&at, end, &commands) ||
                                  commands > (size_t)(end - at) || whole > MOST_SIZE)) {
        status = TITELLUS_DAMAGED;
    }
    if (status == TITELLUS_OK) {
        unpacker u = {
            .commands = at,
            .commands_end = at + commands,
            .data = at + commands,
            .data_end = end,
            .whole = (size_t)whole,
        };
        u.out = tit_guard_calloc(guard, u.whole + TIJ_PROFILE_HEADER, 1U);
        if (u.out == NULL) {
            status = tit_guard_status(guard);
        } else if (unpack(&u)) {
            *profile = u.out;
            *size = u.size;
        } else {
            tit_guard_free(guard, u.out);
            status = TITELLUS_DAMAGED;
        }
    }
    tit_guard_free(guard, packed);
    return status;
}
