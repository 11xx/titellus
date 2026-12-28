#include "boxes.h"

#include <stdbool.h>
#include <string.h>

enum {
    SIGNATURE_SIZE = 12,
};

static const uint32_t last_part = UINT32_C(1) << 31;

typedef struct box {
    const uint8_t *type;
    const uint8_t *content;
    size_t size; /* of the content */
} box;

/* What the boxes so far have shown. */
typedef struct state {
    size_t boxes;
    uint32_t parts;
    bool whole; /* the codestream is complete */
} state;

static uint32_t load_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static bool is_type(const box *b, const char *type) {
    return memcmp(b->type, type, 4) == 0;
}

/* Takes the box at the start of the data and returns the bytes it fills, or 0 when it does not fit. */
static size_t take_box(const uint8_t *data, size_t size, box *out) {
    if (size < 8) {
        return 0;
    }
    size_t header = 8;
    uint64_t length = load_be32(data);
    if (length == 0) {
        length = size;
    } else if (length == 1) {
        if (size < 16) {
            return 0;
        }
        header = 16;
        length = (uint64_t)load_be32(data + 8) << 32 | load_be32(data + 12);
    }
    if (length < header || length > size) {
        return 0;
    }
    *out = (box){
        .type = data + 4,
        .content = data + header,
        .size = (size_t)length - header,
    };
    return (size_t)length;
}

static const char *check_part(const box *b, state *seen) {
    if (b->size < 4) {
        return "a part of the codestream has no number";
    }
    uint32_t number = load_be32(b->content);
    if (seen->whole || (number & ~last_part) != seen->parts) {
        return "the parts of the codestream are out of order";
    }
    seen->parts += 1;
    seen->whole = (number & last_part) != 0;
    return NULL;
}

static const char *check_box(const box *b, state *seen) {
    if ((seen->boxes == 0) != is_type(b, "ftyp")) {
        return "the box of the file type is not the second one";
    }
    if (is_type(b, "ftyp") && (b->size < 4 || memcmp(b->content, "jxl ", 4) != 0)) {
        return "the file type is not that of JPEG XL";
    }
    if (is_type(b, "jxlp")) {
        return check_part(b, seen);
    }
    if (is_type(b, "jxlc")) {
        if (seen->whole || seen->parts != 0) {
            return "the file holds more than one codestream";
        }
        seen->whole = true;
    }
    return NULL;
}

const char *bench_boxes_check(const uint8_t *data, size_t size) {
    static const uint8_t signature[SIGNATURE_SIZE] = {0, 0, 0, 12, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
    state seen = {0};
    if (size >= 2 && data[0] == 0xFF && data[1] == 0x0A) {
        return NULL;
    }
    if (size < sizeof signature || memcmp(data, signature, sizeof signature) != 0) {
        return "the file has no signature of JPEG XL";
    }
    for (size_t at = sizeof signature; at < size; seen.boxes += 1) {
        box b;
        size_t length = take_box(data + at, size - at, &b);
        if (length == 0) {
            return "a box does not fit into the file";
        }
        const char *why = check_box(&b, &seen);
        if (why != NULL) {
            return why;
        }
        at += length;
    }
    return seen.whole ? NULL : "the codestream lacks its end";
}
