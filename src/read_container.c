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

typedef struct part {
    const uint8_t *data; /* null when it is missing */
    size_t size;
} part;

/* What the boxes hold of the codestream: all of it in one box, or numbered parts. */
typedef struct findings {
    part first; /* of those in the file */
    size_t size; /* of all */
    uint32_t count;
    uint32_t above; /* one more than the highest number so far */
    uint32_t wanted; /* how many there have to be, or 0 while the last one has not come */
    bool any_order; /* the version of the file allows it */
    part *parts; /* where to note as many as were counted before, by number, or null */
    uint32_t room;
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

static bool is_complete(const findings *f) {
    return f->wanted > 0U && f->count == f->wanted;
}

/* False when the part has come before. One with a number beyond the room has a gap before it, and is of no use. */
static bool add_part(findings *f, uint32_t number, const uint8_t *data, size_t size) {
    const part p = {.data = data, .size = size};
    if (f->count == 0U) {
        f->first = p;
    }
    f->size += size;
    f->count += 1U;
    f->above = (number < f->above) ? f->above : number + 1U;
    if (f->parts != NULL && number < f->room) {
        if (f->parts[number].data != NULL) {
            return false;
        }
        f->parts[number] = p;
    }
    return true;
}

/* False when a box of the codestream stands where none may. */
static bool add_box(findings *f, const box *b) {
    if (has_type(b, "jxlc")) {
        if (f->count > 0U) {
            return false;
        }
        f->wanted = 1U;
        return add_part(f, 0U, b->content, b->size);
    }
    if (!has_type(b, "jxlp")) {
        return true;
    }
    if (is_complete(f)) {
        return false;
    }
    if (b->size < INDEX_BYTES) {
        return b->is_cut;
    }
    const uint32_t index = read_big(b->content);
    const uint32_t number = index & ~(uint32_t)LAST_PART;
    if (number != f->count && !f->any_order) {
        return false;
    }
    if (number != index) {
        if (f->wanted > 0U || number < f->above) {
            return false;
        }
        f->wanted = number + 1U;
    }
    return (f->wanted == 0U || number < f->wanted) &&
           add_part(f, number, b->content + INDEX_BYTES, b->size - INDEX_BYTES);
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
        f->any_order = f->any_order || (is_first && b.content[sizeof brand] > 0U);
    }
    return is_complete(f) ? TITELLUS_OK : TITELLUS_CUT_OFF;
}

/* Puts the parts together, up to the first one that is missing. */
static titellus_status join(tit_guard *guard, const uint8_t *first, const uint8_t *end, const findings *found,
                            tit_codestream *stream) {
    findings f = {.room = found->count};
    f.parts = tit_guard_calloc(guard, f.room, sizeof *f.parts);
    stream->joined = tit_guard_alloc(guard, found->size + 1U, 1U);
    if (f.parts != NULL && stream->joined != NULL) {
        stream->rest = search(first, end, &f);
        for (uint32_t i = 0; i < f.room && f.parts[i].data != NULL; ++i) {
            memcpy(stream->joined + stream->size, f.parts[i].data, f.parts[i].size);
            stream->size += f.parts[i].size;
        }
        stream->data = stream->joined;
    }
    tit_guard_free(guard, f.parts);
    return (stream->data != NULL) ? TITELLUS_OK : tit_guard_status(guard);
}

static titellus_status open_boxes(tit_guard *guard, const uint8_t *file, size_t size, tit_codestream *stream) {
    const uint8_t *const first = file + sizeof box_signature;
    findings f = {0};
    stream->rest = search(first, file + size, &f);
    if (f.count == 0U) {
        return stream->rest;
    }
    if (f.count > 1U || (f.any_order && f.wanted != 1U)) {
        return join(guard, first, file + size, &f, stream);
    }
    stream->data = f.first.data;
    stream->size = f.first.size;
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
