#include "jpeg_parse.h"

#include <string.h>

#include "jpeg_scan.h"

enum {
    MOST_LOW_BIT = 10,
    MOST_BETWEEN = 65535, /* bytes in one place between markers */
    MOST_TAIL = 65793 + (1 << 22) - 1,
    MOST_PADDING = (1 << 24) - 1,
    NO_QUANT = 0xFF,
};

typedef struct parser {
    tit_guard *guard;
    const uint8_t *data;
    size_t size;
    size_t at;
    tij_jpeg *jpeg;
    tij_decoders *decoders;
    uint8_t quant_slots[TIJ_COMPONENTS]; /* as the frame names them */
    bool is_progressive;
    bool has_frame;
    bool has_interval;
    uint8_t next_bits[TIJ_COMPONENTS][TIJ_COEFFICIENTS]; /* one more than the bit that the last scan ended with, or 0 */
} parser;

static uint32_t read_big(const uint8_t *p) {
    return (uint32_t)p[0] << 8U | p[1];
}

/* A marker that says something here. Restart markers belong into scans. */
static bool is_marker(uint32_t byte) {
    return byte >= TIJ_FRAME_BASELINE && byte != 0xC8U && byte != TIJ_COMMENT + 1 &&
           (byte < TIJ_RESTART || (byte >= TIJ_END && byte < TIJ_APP + 16) || byte == TIJ_COMMENT);
}

static bool put_marker(parser *p, uint32_t marker) {
    tij_jpeg *j = p->jpeg;
    if (!tij_grow(p->guard, (void **)&j->markers, &j->marker_room, j->marker_count, 1U)) {
        return false;
    }
    j->markers[j->marker_count++] = (uint8_t)marker;
    return true;
}

static bool put_segment(parser *p, tij_segments *list, const uint8_t *data, size_t size) {
    if (!tij_grow(p->guard, (void **)&list->items, &list->room, list->count, sizeof *list->items)) {
        return false;
    }
    list->items[list->count++] = (tij_segment){.bytes = {.data = data, .size = size}};
    return true;
}

static titellus_status read_frame(parser *p, const uint8_t *s, size_t size, uint32_t marker) {
    tij_jpeg *j = p->jpeg;
    if (p->has_frame || size < 6U) {
        return TITELLUS_DAMAGED;
    }
    if (s[0] != 8U || (s[5] != 1U && s[5] != TIJ_COMPONENTS)) {
        return TITELLUS_UNSUPPORTED;
    }
    j->height = read_big(s + 1);
    j->width = read_big(s + 3);
    j->component_count = s[5];
    if (size != 6U + 3U * (size_t)j->component_count || j->width == 0U) {
        return TITELLUS_DAMAGED;
    }
    if (j->height == 0U) {
        return TITELLUS_UNSUPPORTED; /* it comes behind the first scan */
    }
    for (uint32_t i = 0; i < j->component_count; ++i) {
        const uint8_t *c = s + 6U + 3U * (size_t)i;
        tij_component *to = &j->components[i];
        to->id = c[0];
        to->across = c[1] >> 4U;
        to->down = c[1] & 15U;
        to->quant = NO_QUANT;
        p->quant_slots[i] = c[2];
        if (to->across == 0U || to->down == 0U || c[2] >= TIJ_QUANT_TABLES) {
            return TITELLUS_DAMAGED;
        }
        if (to->across > 2U || to->down > 2U || to->across > j->components[0].across ||
            to->down > j->components[0].down) {
            return TITELLUS_UNSUPPORTED;
        }
        for (uint32_t k = 0; k < i; ++k) {
            if (j->components[k].id == to->id) {
                return TITELLUS_DAMAGED;
            }
        }
    }
    p->has_frame = true;
    p->is_progressive = marker == TIJ_FRAME_PROGRESSIVE;
    /* Every block takes a bit at the least. So a few bytes cannot ask for much memory. */
    const uint64_t blocks = (uint64_t)tij_divide_up(j->width, 8U) * tij_divide_up(j->height, 8U);
    if (blocks / 8U > p->size) {
        return TITELLUS_CUT_OFF;
    }
    const titellus_status status = tij_jpeg_open_blocks(p->guard, j);
    if (status == TITELLUS_OK) {
        tit_guard_start(p->guard, tij_most_scan_blocks(j));
    }
    return status;
}

static titellus_status read_huffman(parser *p, const uint8_t *s, size_t size) {
    enum { FRONT = 1 + TIJ_CODE_LENGTHS };
    tij_jpeg *j = p->jpeg;
    if (size == 0U) {
        return TITELLUS_UNSUPPORTED;
    }
    for (size_t at = 0; at < size;) {
        if (size - at < FRONT || s[at] >> 4U > 1U || (s[at] & 15U) >= TIJ_HUFFMAN_SLOTS) {
            return TITELLUS_DAMAGED;
        }
        if (!tij_grow(p->guard, (void **)&j->huffman, &j->huffman_room, j->huffman_count, sizeof *j->huffman)) {
            return tit_guard_status(p->guard);
        }
        tij_huffman *h = &j->huffman[j->huffman_count++];
        *h = (tij_huffman){.is_ac = s[at] >> 4U, .slot = s[at] & 15U};
        uint32_t count = 0;
        for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n) {
            h->counts[n] = s[at + n];
            count += s[at + n];
        }
        at += FRONT;
        if (count > sizeof h->symbols || count > size - at) {
            return TITELLUS_DAMAGED;
        }
        bool seen[256] = {false};
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t symbol = s[at + i];
            if (seen[symbol] || (h->is_ac == 0U && symbol > 11U)) {
                return TITELLUS_DAMAGED;
            }
            seen[symbol] = true;
            h->symbols[i] = (uint8_t)symbol;
        }
        at += count;
        h->is_last = at == size;
        tij_decoder *d = (h->is_ac != 0U) ? &p->decoders->ac[h->slot] : &p->decoders->dc[h->slot];
        if (count == 0U || !tij_decoder_open(h, d)) {
            return (count == 0U) ? TITELLUS_UNSUPPORTED : TITELLUS_DAMAGED;
        }
    }
    return TITELLUS_OK;
}

static titellus_status read_quants(parser *p, const uint8_t *s, size_t size) {
    tij_jpeg *j = p->jpeg;
    if (size == 0U) {
        return TITELLUS_UNSUPPORTED;
    }
    for (size_t at = 0; at < size;) {
        const uint32_t precision = s[at] >> 4U;
        const uint32_t slot = s[at] & 15U;
        const size_t bytes = (size_t)TIJ_COEFFICIENTS << (precision & 1U);
        if (precision > 1U || slot >= TIJ_QUANT_TABLES || size - at - 1U < bytes) {
            return TITELLUS_DAMAGED;
        }
        if (j->quant_count == TIJ_QUANT_TABLES) {
            return TITELLUS_UNSUPPORTED;
        }
        tij_quant *q = &j->quants[j->quant_count++];
        *q = (tij_quant){.precision = (uint8_t)precision, .slot = (uint8_t)slot};
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            const uint32_t value = (precision == 0U) ? s[at + 1U + i] : read_big(s + at + 1U + 2U * (size_t)i);
            if (value == 0U || value > TIJ_MOST_QUANT) {
                return (value == 0U) ? TITELLUS_DAMAGED : TITELLUS_UNSUPPORTED;
            }
            q->values[i] = (uint16_t)value;
        }
        at += 1U + bytes;
        q->is_last = at == size;
    }
    return TITELLUS_OK;
}

/*
 * Whether a scan brings bits of coefficients that come right behind those that are known. Files that bring some twice
 * cannot be made again from what the last scan leaves.
 */
static bool adds_bits(parser *p, const tij_scan *scan) {
    for (uint32_t i = 0; i < scan->count; ++i) {
        uint8_t *next = p->next_bits[scan->parts[i].component];
        for (uint32_t k = scan->first; k <= scan->last; ++k) {
            if (next[k] != ((scan->high == 0U) ? 0U : scan->high + 1U)) {
                return false;
            }
            next[k] = (uint8_t)(scan->low + 1U);
        }
    }
    return true;
}

static bool is_scan_sound(const parser *p, const tij_scan *scan) {
    if (!p->is_progressive) {
        return scan->first == 0U && scan->last == TIJ_COEFFICIENTS - 1U && scan->high == 0U && scan->low == 0U;
    }
    return scan->first <= scan->last && scan->last < TIJ_COEFFICIENTS && scan->low <= MOST_LOW_BIT &&
           (scan->high == 0U || scan->high == scan->low + 1U) && (scan->first == 0U || scan->count == 1U) &&
           (scan->first > 0U || scan->last == 0U);
}

static titellus_status read_scan(parser *p, const uint8_t *s, size_t size) {
    tij_jpeg *j = p->jpeg;
    if (!p->has_frame || size < 1U || size != 4U + 2U * (size_t)s[0] || s[0] == 0U || s[0] > j->component_count) {
        return TITELLUS_DAMAGED;
    }
    if (j->scan_count == TIJ_MOST_SCANS) {
        return TITELLUS_UNSUPPORTED;
    }
    if (!tij_grow(p->guard, (void **)&j->scans, &j->scan_room, j->scan_count, sizeof *j->scans)) {
        return tit_guard_status(p->guard);
    }
    tij_scan *scan = &j->scans[j->scan_count++];
    *scan = (tij_scan){.count = s[0]};
    for (uint32_t i = 0; i < scan->count; ++i) {
        const uint8_t *from = s + 1U + 2U * (size_t)i;
        uint32_t c = 0;
        while (c < j->component_count && j->components[c].id != from[0]) {
            c += 1U;
        }
        for (uint32_t k = 0; k < i; ++k) {
            c = (scan->parts[k].component == c) ? j->component_count : c;
        }
        if (c == j->component_count || from[1] >> 4U >= TIJ_HUFFMAN_SLOTS || (from[1] & 15U) >= TIJ_HUFFMAN_SLOTS) {
            return TITELLUS_DAMAGED;
        }
        scan->parts[i] = (tij_scan_part){(uint8_t)c, from[1] >> 4U, from[1] & 15U};
    }
    const uint8_t *last = s + size - 3U;
    scan->first = last[0];
    scan->last = last[1];
    scan->high = last[2] >> 4U;
    scan->low = last[2] & 15U;
    if (!is_scan_sound(p, scan)) {
        return TITELLUS_DAMAGED;
    }
    return adds_bits(p, scan) ? TITELLUS_OK : TITELLUS_UNSUPPORTED;
}

/* Reads a segment, which starts behind its marker. */
static titellus_status read_segment(parser *p, uint32_t marker) {
    tij_jpeg *j = p->jpeg;
    const uint8_t *s = p->data + p->at;
    const size_t left = p->size - p->at;
    if (left < 2U || read_big(s) > left) {
        return TITELLUS_CUT_OFF;
    }
    const size_t size = read_big(s);
    if (size < 2U) {
        return TITELLUS_DAMAGED;
    }
    p->at += size;
    titellus_status status = TITELLUS_OK;
    switch (marker) {
    case TIJ_FRAME_BASELINE:
    case TIJ_FRAME_EXTENDED:
    case TIJ_FRAME_PROGRESSIVE:
        return read_frame(p, s + 2, size - 2U, marker);
    case TIJ_HUFFMAN:
        return read_huffman(p, s + 2, size - 2U);
    case TIJ_QUANT:
        return read_quants(p, s + 2, size - 2U);
    case TIJ_INTERVAL:
        if (size != 4U) {
            return TITELLUS_DAMAGED;
        }
        if (p->has_interval && j->interval != read_big(s + 2)) {
            return TITELLUS_UNSUPPORTED; /* a JPEG XL file has room for one */
        }
        p->has_interval = true;
        j->interval = read_big(s + 2);
        return TITELLUS_OK;
    case TIJ_SCAN:
        status = read_scan(p, s + 2, size - 2U);
        return (status == TITELLUS_OK) ? tij_scan_read(p->guard, j, p->decoders, p->data, p->size, &p->at) : status;
    default:
        break;
    }
    if (marker < TIJ_APP) {
        return TITELLUS_UNSUPPORTED; /* arithmetic codes, lossless or layered pictures, and the like */
    }
    return put_segment(p, (marker == TIJ_COMMENT) ? &j->comments : &j->apps, s - 1, size + 1U)
               ? TITELLUS_OK
               : tit_guard_status(p->guard);
}

/* Goes to the next marker. What stands before it belongs to none. */
static titellus_status find_marker(parser *p, uint32_t *marker) {
    const size_t from = p->at;
    size_t at = from;
    while (at + 1U < p->size && (p->data[at] != 0xFFU || !is_marker(p->data[at + 1U]))) {
        at += 1U;
    }
    if (at + 1U >= p->size) {
        return TITELLUS_CUT_OFF;
    }
    if (at > from) {
        if (at - from > MOST_BETWEEN) {
            return TITELLUS_UNSUPPORTED;
        }
        if (!put_marker(p, TIJ_BETWEEN) || !put_segment(p, &p->jpeg->between, p->data + from, at - from)) {
            return tit_guard_status(p->guard);
        }
    }
    *marker = p->data[at + 1U];
    p->at = at + 2U;
    return put_marker(p, *marker) ? TITELLUS_OK : tit_guard_status(p->guard);
}

/*
 * Finds the table of each component. JPEG XL keeps one for each, and others only when they equal the one before them.
 */
static titellus_status match_quants(parser *p) {
    tij_jpeg *j = p->jpeg;
    bool is_used[TIJ_QUANT_TABLES] = {false};
    for (uint32_t i = 0; i < j->quant_count; ++i) {
        for (uint32_t c = 0; c < j->component_count; ++c) {
            if (j->components[c].quant == NO_QUANT && j->quants[i].slot == p->quant_slots[c]) {
                j->components[c].quant = (uint8_t)i;
                is_used[i] = true;
            }
        }
    }
    for (uint32_t c = 0; c < j->component_count; ++c) {
        if (j->components[c].quant == NO_QUANT) {
            return TITELLUS_DAMAGED;
        }
    }
    for (uint32_t i = 0; i < j->quant_count; ++i) {
        const tij_quant *q = &j->quants[i];
        if (!is_used[i] && (i == 0U || memcmp(q->values, q[-1].values, sizeof q->values) != 0)) {
            return TITELLUS_UNSUPPORTED;
        }
    }
    return (j->quant_count < TIJ_QUANT_TABLES) ? TITELLUS_OK : TITELLUS_UNSUPPORTED;
}

static titellus_status finish(parser *p) {
    tij_jpeg *j = p->jpeg;
    j->tail = (tij_bytes){.data = p->data + p->at, .size = p->size - p->at};
    if (!p->has_frame || j->scan_count == 0U) {
        return TITELLUS_DAMAGED;
    }
    if (j->tail.size > MOST_TAIL || j->padding_count > MOST_PADDING) {
        return TITELLUS_UNSUPPORTED;
    }
    return match_quants(p);
}

titellus_status tij_jpeg_parse(tit_guard *guard, const uint8_t *data, size_t size, tij_jpeg *jpeg) {
    *jpeg = (tij_jpeg){0};
    if (size < 2U || data[0] != 0xFFU || data[1] != TIJ_START) {
        return (size < 2U && (size == 0U || data[0] == 0xFFU)) ? TITELLUS_CUT_OFF : TITELLUS_NOT_JXL;
    }
    parser p = {.guard = guard, .data = data, .size = size, .at = 2U, .jpeg = jpeg};
    p.decoders = tit_guard_calloc(guard, 1U, sizeof *p.decoders);
    if (p.decoders == NULL) {
        return tit_guard_status(guard);
    }
    titellus_status status = TITELLUS_OK;
    for (uint32_t marker = 0; status == TITELLUS_OK && marker != TIJ_END;) {
        status = (jpeg->marker_count + 2U > TIJ_MOST_MARKERS) ? TITELLUS_UNSUPPORTED : find_marker(&p, &marker);
        if (status == TITELLUS_OK && marker != TIJ_END) {
            status = read_segment(&p, marker);
        }
    }
    tit_guard_free(guard, p.decoders);
    return (status == TITELLUS_OK) ? finish(&p) : status;
}

void tij_jpeg_find_size(const uint8_t *data, size_t size, uint32_t *width, uint32_t *height) {
    for (size_t at = 2; at + 9U <= size;) {
        const uint32_t marker = data[at + 1U];
        if (data[at] != 0xFFU || !is_marker(marker)) {
            at += 1U;
            continue;
        }
        if (marker >= TIJ_FRAME_BASELINE && marker <= TIJ_FRAME_PROGRESSIVE) {
            *height = read_big(data + at + 5U);
            *width = read_big(data + at + 7U);
            return;
        }
        at += 2U + read_big(data + at + 2U);
    }
}
