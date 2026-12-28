#include "read_container.h"

#include <string.h>

enum {
    BOX_HEADER = 8,
    LARGE_BOX_HEADER = 16,
    TYPE_BYTES = 4,
    INDEX_BYTES = 4,
    LAST_PART = INT32_MIN, /* the highest bit of an index */
};

static const uint8_t bare_signature[2] = {0xFFU, 0x0AU};
static const uint8_t brand[7] = {'j', 'x', 'l', ' ', 0U, 0U, 0U}; /* and its version, of which readers take 0 and 1 */
static const uint8_t box_signature[12] = {0U, 0U, 0U, 12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U};

typedef struct box {
    const uint8_t *type;
    const uint8_t *content;
    size_t size;
    bool is_cut; /* reaches over the end of the file */
} box;

/* What the boxes hold of the codestream: all of it in one box, or parts that follow each other. */
typedef struct findings {
    const uint8_t *data; /* of the first */
    size_t size; /* of all */
    uint32_t count;
    bool is_complete;
    uint8_t *joined; /* where to put the parts together, or null */
} findings;

static uint32_t read_big(const uint8_t *p) {
    return (uint32_t)p[0] << 24U | (uint32_t)p[1] << 16U | (uint32_t)p[2] << 8U | p[3];
}

static bool has_type(const box *b, const char *type) {
    return memcmp(b->type, type, TYPE_BYTES) == 0;
}

/* Takes the next box, which has to start before the end. */
static titellus_status next_box(const uint8_t **at, const uint8_t *end, box *b) {
    const uint8_t *p = *at;
    const size_t left = (size_t)(end - p);
    if (left < BOX_HEADER) {
        return TITELLUS_CUT_OFF;
    }
    uint64_t size = read_big(p);
    size_t header = BOX_HEADER;
    if (size == 0U) {
        size = left; /* the last box may leave its size open */
    } else if (size == 1U) {
        header = LARGE_BOX_HEADER;
        if (left < header) {
            return TITELLUS_CUT_OFF;
        }
        size = (uint64_t)read_big(p + 8) << 32U | read_big(p + 12);
    }
    if (size < header) {
        return TITELLUS_DAMAGED;
    }
    const bool is_cut = size > left;
    const size_t inside = is_cut ? left : (size_t)size;
    *b = (box){.type = p + 4, .content = p + header, .size = inside - header, .is_cut = is_cut};
    *at = p + inside;
    return TITELLUS_OK;
}

static void add_content(findings *f, const uint8_t *data, size_t size) {
    if (f->count == 0U) {
        f->data = data;
    }
    if (f->joined != NULL) {
        memcpy(f->joined + f->size, data, size);
    }
    f->size += size;
    f->count += 1U;
}

/* False when a box of the codestream stands where none may. */
static bool add_box(findings *f, const box *b) {
    if (has_type(b, "jxlc")) {
        if (f->count > 0U) {
            return false;
        }
        add_content(f, b->content, b->size);
        f->is_complete = true;
        return true;
    }
    if (!has_type(b, "jxlp")) {
        return true;
    }
    if (f->is_complete) {
        return false;
    }
    if (b->size < INDEX_BYTES) {
        return b->is_cut;
    }
    const uint32_t index = read_big(b->content);
    if ((index & ~(uint32_t)LAST_PART) != f->count) {
        return false;
    }
    add_content(f, b->content + INDEX_BYTES, b->size - INDEX_BYTES);
    f->is_complete = (index & (uint32_t)LAST_PART) != 0U;
    return true;
}

/* What other brands follow the first one is left open, as all readers do. */
static bool is_brand_known(const box *b) {
    enum { LEAST = 12, NEWEST = 1 };
    return b->size >= LEAST && memcmp(b->content, brand, sizeof brand) == 0 && b->content[sizeof brand] <= NEWEST;
}

/* Goes through all boxes behind the signature, up to the first fault. */
static titellus_status search(const uint8_t *at, const uint8_t *end, findings *f) {
    for (bool is_first = true; at < end; is_first = false) {
        box b;
        const titellus_status status = next_box(&at, end, &b);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (is_first != has_type(&b, "ftyp") || !add_box(f, &b)) {
            return TITELLUS_DAMAGED;
        }
        if (b.is_cut) {
            return TITELLUS_CUT_OFF;
        }
        if (is_first && !is_brand_known(&b)) {
            return TITELLUS_DAMAGED;
        }
    }
    return f->is_complete ? TITELLUS_OK : TITELLUS_CUT_OFF;
}

static titellus_status open_boxes(tit_guard *guard, const uint8_t *file, size_t size, tit_codestream *stream) {
    const uint8_t *const first = file + sizeof box_signature;
    findings f = {0};
    stream->rest = search(first, file + size, &f);
    if (f.count == 0U) {
        return stream->rest;
    }
    if (f.count > 1U) {
        stream->joined = tit_guard_alloc(guard, f.size + 1U, 1U);
        if (stream->joined == NULL) {
            return tit_guard_status(guard);
        }
        f = (findings){.joined = stream->joined};
        search(first, file + size, &f);
        f.data = stream->joined;
    }
    stream->data = f.data;
    stream->size = f.size;
    return TITELLUS_OK;
}

static bool starts_with(const uint8_t *file, size_t size, const uint8_t *signature, size_t length) {
    return size > 0U && memcmp(file, signature, (size < length) ? size : length) == 0;
}

titellus_status tit_codestream_open(tit_guard *guard, const uint8_t *file, size_t size, tit_codestream *stream) {
    *stream = (tit_codestream){0};
    if (starts_with(file, size, bare_signature, sizeof bare_signature)) {
        *stream = (tit_codestream){.data = file, .size = size};
        return (size < sizeof bare_signature) ? TITELLUS_CUT_OFF : TITELLUS_OK;
    }
    if (starts_with(file, size, box_signature, sizeof box_signature)) {
        return (size < sizeof box_signature) ? TITELLUS_CUT_OFF : open_boxes(guard, file, size, stream);
    }
    return (size == 0U) ? TITELLUS_CUT_OFF : TITELLUS_NOT_JXL;
}

void tit_codestream_close(tit_guard *guard, tit_codestream *stream) {
    tit_guard_free(guard, stream->joined);
    *stream = (tit_codestream){0};
}
