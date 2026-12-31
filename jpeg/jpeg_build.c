#include "jpeg_build.h"

#include <string.h>

#include "block_mask.h"
#include "cpu.h"

enum {
    BUFFER = 1 << 16,
    BLOCK_ROOM = 1024, /* that a block takes at the most, all but the bits that a run has kept */
    MOST_RUN = 0x7FFF,
    MOST_KEPT = (1 << 16) - 63, /* bits of a run before it is ended early, which all writers have to agree on */
    ZERO_RUN = 0xF0,
    MOST_IDLE = 4, /* runs of 16 zeros in a block */
    ROWS_AT_ONCE = 16,
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

/* The code of each symbol above its length; 0 for a symbol without one. */
typedef struct encoder {
    uint32_t codes[256];
} encoder;

typedef struct builder {
    tit_guard *guard;
    const tij_jpeg *jpeg;
    const tij_sink *sink;
    bool is_full; /* the sink takes no more */
    bool is_wrong; /* something has no code */
    bool has_interval;
    bool is_progressive;
    uint64_t bits; /* the last count bits are still to be written */
    uint32_t count; /* below 32 between two calls */
    size_t size; /* of the buffer */
    uint32_t padding_at;
    uint32_t apps; /* how many of each have been written */
    uint32_t comments;
    uint32_t between;
    uint32_t huffman;
    uint32_t quants;
    uint32_t scans;
    uint16_t known[TIJ_COMPONENTS][TIJ_COEFFICIENTS]; /* the bits of each coefficient that scans have brought */
    const encoder *run_code; /* of the run at hand */
    uint32_t run; /* empty blocks that are not written yet */
    uint32_t kept_count;
    encoder dc[TIJ_HUFFMAN_SLOTS];
    encoder ac[TIJ_HUFFMAN_SLOTS];
    uint8_t kept[MOST_KEPT + 64]; /* more bits of the coefficients in these blocks, one in each byte */
    uint8_t buffer[BUFFER];
} builder;

static void send(builder *b, const uint8_t *data, size_t size) {
    b->is_full = b->is_full || (size > 0U && !b->sink->take(b->sink->context, data, size));
}

static void send_buffer(builder *b) {
    send(b, b->buffer, b->size);
    b->size = 0;
}

static ALWAYS_INLINE void make_room(builder *b) {
    if (__builtin_expect(b->size > BUFFER - BLOCK_ROOM, 0)) {
        send_buffer(b);
    }
}

static void put_byte(builder *b, uint32_t byte) {
    b->buffer[b->size++] = (uint8_t)byte;
    if (byte == 0xFFU) {
        b->buffer[b->size++] = 0;
    }
}

/* Up to 32 bits. */
static ALWAYS_INLINE void put(builder *b, uint32_t value, uint32_t count) {
    b->bits = b->bits << count | value;
    b->count += count;
    if (b->count < 32U) {
        return;
    }
    b->count -= 32U;
    const uint32_t word = (uint32_t)(b->bits >> b->count);
    if (__builtin_expect(((~word - 0x01010101U) & word & 0x80808080U) == 0U, 1)) { /* no byte is 0xFF */
        const uint32_t turned = __builtin_bswap32(word);
        memcpy(b->buffer + b->size, &turned, sizeof turned);
        b->size += sizeof turned;
        return;
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        put_byte(b, word >> (24U - 8U * i) & 0xFFU);
    }
}

static ALWAYS_INLINE void put_symbol(builder *b, const encoder *e, uint32_t symbol, uint32_t extra, uint32_t bits) {
    const uint32_t code = e->codes[symbol];
    b->is_wrong |= code == 0U;
    put(b, code >> 8U << bits | extra, (code & 0xFFU) + bits);
}

static uint32_t next_padding(builder *b) {
    if (b->jpeg->padding == NULL) {
        return 1U;
    }
    if (b->padding_at == b->jpeg->padding_count) {
        b->is_wrong = true;
        return 1U;
    }
    return b->jpeg->padding[b->padding_at++];
}

/* Fills up the last byte. */
static void finish_byte(builder *b) {
    while ((b->count & 7U) != 0U) {
        put(b, next_padding(b), 1U);
    }
    for (; b->count > 0U; b->count -= 8U) {
        put_byte(b, (uint32_t)(b->bits >> (b->count - 8U)) & 0xFFU);
    }
}

static uint32_t width_of(uint32_t size) {
    return (size == 0U) ? 0U : 32U - (uint32_t)__builtin_clz(size);
}

/* The bits that stand for a number of this many bits: those of numbers below zero are turned over. */
static ALWAYS_INLINE uint32_t bits_of(int32_t value, uint32_t width) {
    return (uint32_t)(value + (value >> 31)) & ((1U << width) - 1U);
}

static ALWAYS_INLINE uint32_t size_of(int32_t value) {
    return (uint32_t)((value < 0) ? -value : value);
}

static ALWAYS_INLINE void put_dc(builder *b, const encoder *e, int32_t value, int32_t *last) {
    const int32_t difference = value - *last;
    const uint32_t width = width_of(size_of(difference));
    *last = value;
    put_symbol(b, e, width, bits_of(difference, width), width);
}

static ALWAYS_INLINE void put_zero_runs(builder *b, const encoder *e, uint32_t count) {
    for (; count > 0U; --count) {
        put_symbol(b, e, ZERO_RUN, 0U, 0U);
    }
}

static ALWAYS_INLINE void put_block(builder *b, const encoder *dc, const encoder *ac, uint32_t idle, int32_t *last,
                                    const int16_t *block) {
    uint32_t before = 0;
    put_dc(b, dc, block[0], last);
    for (uint64_t mask = tij_block_mask(block) & ~UINT64_C(1); mask != 0U; mask &= mask - 1U) {
        const uint32_t k = (uint32_t)__builtin_ctzll(mask);
        const uint32_t zeros = k - before - 1U;
        const uint32_t width = width_of(size_of(block[k]));
        put_zero_runs(b, ac, zeros >> 4U);
        put_symbol(b, ac, (zeros & 15U) << 4U | (width & 15U), bits_of(block[k], width), width);
        before = k;
    }
    put_zero_runs(b, ac, idle);
    if (63U - before > 16U * idle) {
        put_symbol(b, ac, 0U, 0U, 0U);
    }
}

/* Writes the run of empty blocks. */
static void end_run(builder *b) {
    if (b->run == 0U) {
        return;
    }
    const uint32_t width = width_of(b->run) - 1U;
    put_symbol(b, b->run_code, width << 4U, b->run - (1U << width), width);
    b->run = 0;
    for (uint32_t i = 0; i < b->kept_count; ++i) {
        make_room(b);
        put(b, b->kept[i], 1U);
    }
    b->kept_count = 0;
}

static void go_on_with_run(builder *b, const encoder *e, bool allowed) {
    b->run_code = e;
    b->run += 1U;
    if (!allowed || b->run == MOST_RUN || b->kept_count > MOST_KEPT) {
        end_run(b);
    }
}

/* Writes the first bits of the coefficients of a block. */
static void put_first(builder *b, const tij_scan *scan, const encoder *dc, const encoder *ac, uint32_t idle,
                      int32_t *last, const int16_t *block) {
    uint32_t before = scan->first;
    if (before == 0U) {
        put_dc(b, dc, block[0] >> scan->low, last);
        before = 1;
    }
    if (before > scan->last) {
        return;
    }
    for (uint32_t k = before; k <= scan->last; ++k) {
        const uint32_t size = size_of(block[k]) >> scan->low;
        if (size == 0U) {
            continue;
        }
        const uint32_t width = width_of(size);
        end_run(b);
        put_zero_runs(b, ac, (k - before) >> 4U);
        const uint32_t extra = (block[k] < 0) ? ~size & ((1U << width) - 1U) : size;
        put_symbol(b, ac, ((k - before) & 15U) << 4U | (width & 15U), extra, width);
        before = k + 1U;
    }
    if (idle > 0U) {
        end_run(b);
        put_zero_runs(b, ac, idle);
    }
    if (scan->last + 1U > before + 16U * idle) {
        go_on_with_run(b, ac, scan->first > 0U);
    }
}

/* Writes one more bit of each coefficient. Those that were zero until now come with their signs. */
static void put_more(builder *b, const tij_scan *scan, const encoder *ac, const int16_t *block) {
    const uint32_t low = scan->low;
    uint32_t k = scan->first;
    if (k == 0U) {
        put(b, (uint32_t)(block[0] >> low) & 1U, 1U);
        k = 1;
    }
    if (k > scan->last) {
        return;
    }
    uint32_t last_new = 0;
    for (uint32_t i = k; i <= scan->last; ++i) {
        last_new = (size_of(block[i]) >> low == 1U) ? i : last_new;
    }
    uint32_t zeros = 0;
    uint8_t more[TIJ_COEFFICIENTS]; /* bits that follow the next symbol */
    uint32_t more_count = 0;
    for (; k <= scan->last; ++k) {
        const uint32_t size = size_of(block[k]) >> low;
        if (size == 0U) {
            zeros += 1U;
            continue;
        }
        while (zeros > 15U && k <= last_new) {
            end_run(b);
            put_zero_runs(b, ac, 1U);
            for (uint32_t i = 0; i < more_count; ++i) {
                put(b, more[i], 1U);
            }
            more_count = 0;
            zeros -= 16U;
        }
        if (size > 1U) {
            more[more_count++] = size & 1U;
            continue;
        }
        end_run(b);
        put_symbol(b, ac, (zeros << 4U | 1U) & 0xFFU, (block[k] < 0) ? 0U : 1U, 1U);
        for (uint32_t i = 0; i < more_count; ++i) {
            put(b, more[i], 1U);
        }
        more_count = 0;
        zeros = 0;
    }
    if (zeros > 0U || more_count > 0U) {
        memcpy(b->kept + b->kept_count, more, more_count);
        b->kept_count += more_count;
        go_on_with_run(b, ac, scan->first > 0U);
    }
}

/* A scan that is being written. */
typedef struct scan_job {
    const tij_scan *scan;
    const encoder *dc[TIJ_COMPONENTS];
    const encoder *ac[TIJ_COMPONENTS];
    int32_t last[TIJ_COMPONENTS]; /* DC of each component */
    uint32_t block;
    uint32_t breaks; /* that have been met */
    uint32_t idle;
} scan_job;

static ALWAYS_INLINE void put_any(builder *b, scan_job *job, uint32_t part, const int16_t *block) {
    const tij_scan *scan = job->scan;
    uint32_t idle = 0;
    make_room(b);
    if (__builtin_expect(job->idle < scan->idle_count, 0) && scan->idle[job->idle].block == job->block) {
        idle = scan->idle[job->idle++].count;
        idle = (idle > MOST_IDLE) ? 0U : idle;
    }
    if (!b->is_progressive) {
        put_block(b, job->dc[part], job->ac[part], idle, &job->last[part], block);
    } else {
        if (job->breaks < scan->break_count && scan->breaks[job->breaks] == job->block) {
            job->breaks += 1U;
            end_run(b);
        }
        if (scan->high == 0U) {
            put_first(b, scan, job->dc[part], job->ac[part], idle, &job->last[part], block);
        } else {
            put_more(b, scan, job->ac[part], block);
        }
    }
    job->block += 1U;
}

static ALWAYS_INLINE void put_mcu(builder *b, scan_job *job, uint32_t x, uint32_t y) {
    const tij_scan *scan = job->scan;
    for (uint32_t i = 0; i < scan->count; ++i) {
        const tij_component *c = &b->jpeg->components[scan->parts[i].component];
        const uint32_t across = (scan->count > 1U) ? c->across : 1U;
        const uint32_t down = (scan->count > 1U) ? c->down : 1U;
        for (uint32_t v = 0; v < down; ++v) {
            const int16_t *row = c->blocks + ((size_t)(y * down + v) * c->columns + (size_t)x * across) * 64U;
            for (uint32_t h = 0; h < across; ++h) {
                put_any(b, job, i, row + (size_t)h * 64U);
            }
        }
    }
}

static ALWAYS_INLINE titellus_status put_any_scan(builder *b, const tij_scan *scan) {
    scan_job job = {.scan = scan};
    for (uint32_t i = 0; i < scan->count; ++i) {
        job.dc[i] = &b->dc[scan->parts[i].dc_slot];
        job.ac[i] = &b->ac[scan->parts[i].ac_slot];
    }
    const tij_scan_shape shape = tij_scan_shape_of(b->jpeg, scan);
    const uint32_t interval = b->has_interval ? b->jpeg->interval : 0U;
    uint32_t left = interval;
    uint32_t restarts = 0;
    for (uint32_t y = 0; y < shape.rows; ++y) {
        for (uint32_t x = 0; x < shape.columns; ++x) {
            if (interval > 0U && left-- == 0U) {
                end_run(b);
                finish_byte(b);
                b->buffer[b->size++] = 0xFF;
                b->buffer[b->size++] = (uint8_t)(TIJ_RESTART + restarts++ % 8U);
                memset(job.last, 0, sizeof job.last);
                left = interval - 1U;
            }
            put_mcu(b, &job, x, y);
        }
        if (b->is_full || b->is_wrong) {
            return b->is_full ? TITELLUS_SINK_FAILED : TITELLUS_DAMAGED;
        }
        if (y % ROWS_AT_ONCE == 0U && !tit_guard_spend(b->guard, 0U)) {
            return tit_guard_status(b->guard);
        }
    }
    end_run(b);
    finish_byte(b);
    send_buffer(b);
    return TITELLUS_OK;
}

#if TIT_X86
TIT_AVX2 static titellus_status put_scan_avx2(builder *b, const tij_scan *scan) {
    return put_any_scan(b, scan);
}
#endif

static titellus_status put_scan(builder *b, const tij_scan *scan) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return put_scan_avx2(b, scan);
    }
#endif
    return put_any_scan(b, scan);
}

static void put_big(uint8_t *to, uint32_t value) {
    to[0] = (uint8_t)(value >> 8U);
    to[1] = (uint8_t)value;
}

/* Sends a segment, of which the front with marker and size is still to be filled in. */
static void send_segment(builder *b, uint32_t marker, uint8_t *segment, size_t size) {
    segment[0] = 0xFF;
    segment[1] = (uint8_t)marker;
    put_big(segment + 2, (uint32_t)size - 2U);
    send(b, segment, size);
}

static bool send_quants(builder *b) {
    uint8_t segment[4 + TIJ_QUANT_TABLES * (1 + 2 * TIJ_COEFFICIENTS)];
    size_t size = 4;
    for (bool is_last = false; !is_last;) {
        if (b->quants == b->jpeg->quant_count) {
            return false;
        }
        const tij_quant *q = &b->jpeg->quants[b->quants++];
        is_last = q->is_last;
        segment[size++] = (uint8_t)(q->precision << 4U | q->slot);
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            if (q->precision > 0U) {
                put_big(segment + size, q->values[i]);
                size += 2U;
            } else {
                segment[size++] = (uint8_t)q->values[i];
            }
        }
    }
    send_segment(b, TIJ_QUANT, segment, size);
    return true;
}

static bool open_encoder(const tij_huffman *h, encoder *e) {
    uint32_t code = 0;
    uint32_t place = 0;
    memset(e, 0, sizeof *e);
    for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n, code <<= 1U) {
        for (uint32_t i = 0; i < h->counts[n]; ++i, ++code) {
            if (place == 256U || code >> n != 0U) {
                return false;
            }
            e->codes[h->symbols[place++]] = code << 8U | n;
        }
    }
    return true;
}

static bool send_huffman(builder *b) {
    enum { MOST_SEGMENT = 65535 + 2 };
    size_t size = 4;
    if (b->size > 0U) {
        send_buffer(b);
    }
    uint8_t *segment = b->buffer; /* large enough for what a size of 16 bits can tell */
    for (bool is_last = false; !is_last;) {
        if (b->huffman == b->jpeg->huffman_count || size + 1U + TIJ_CODE_LENGTHS + 256U > BUFFER) {
            return false;
        }
        const tij_huffman *h = &b->jpeg->huffman[b->huffman++];
        is_last = h->is_last;
        segment[size++] = (uint8_t)(h->is_ac << 4U | h->slot);
        uint32_t count = 0;
        for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n) {
            segment[size++] = (uint8_t)h->counts[n];
            count += h->counts[n];
        }
        if (count > 256U || !open_encoder(h, (h->is_ac != 0U) ? &b->ac[h->slot] : &b->dc[h->slot])) {
            return false;
        }
        memcpy(segment + size, h->symbols, count);
        size += count;
    }
    send_segment(b, TIJ_HUFFMAN, segment, size);
    return true;
}

static void send_frame(builder *b, uint32_t marker) {
    const tij_jpeg *j = b->jpeg;
    uint8_t segment[10 + 3 * TIJ_COMPONENTS];
    segment[4] = 8;
    put_big(segment + 5, j->height);
    put_big(segment + 7, j->width);
    segment[9] = (uint8_t)j->component_count;
    for (uint32_t i = 0; i < j->component_count; ++i) {
        const tij_component *c = &j->components[i];
        uint8_t *to = segment + 10U + 3U * (size_t)i;
        to[0] = c->id;
        to[1] = (uint8_t)(c->across << 4U | c->down);
        to[2] = j->quants[c->quant].slot;
    }
    b->is_progressive = marker == TIJ_FRAME_PROGRESSIVE;
    send_segment(b, marker, segment, 10U + 3U * (size_t)j->component_count);
}

/*
 * Whether a scan only brings bits that are new. No JPEG comes from here with others, and without this a short recipe
 * could ask for the same picture a thousand times over.
 */
static bool brings_news(builder *b, const tij_scan *scan) {
    const uint32_t first = b->is_progressive ? scan->first : 0U;
    const uint32_t last = b->is_progressive ? scan->last : TIJ_COEFFICIENTS - 1U;
    const uint32_t low = b->is_progressive ? scan->low : 0U;
    const uint32_t bits = (b->is_progressive && scan->high > 0U) ? 1U << low : UINT32_C(0xFFFF) << low & 0xFFFFU;
    for (uint32_t i = 0; i < scan->count; ++i) {
        uint16_t *known = b->known[scan->parts[i].component];
        for (uint32_t k = first; k <= last; ++k) {
            if ((known[k] & bits) != 0U) {
                return false;
            }
            known[k] = (uint16_t)(known[k] | bits);
        }
    }
    return true;
}

static titellus_status send_scan(builder *b) {
    if (b->scans == b->jpeg->scan_count) {
        return TITELLUS_DAMAGED;
    }
    const tij_scan *scan = &b->jpeg->scans[b->scans++];
    if (!brings_news(b, scan)) {
        return TITELLUS_DAMAGED;
    }
    if (!tit_guard_spend(b->guard, tij_scan_blocks(b->jpeg, scan))) {
        return tit_guard_status(b->guard);
    }
    uint8_t segment[8 + 2 * TIJ_COMPONENTS];
    segment[4] = scan->count;
    for (uint32_t i = 0; i < scan->count; ++i) {
        segment[5U + 2U * i] = b->jpeg->components[scan->parts[i].component].id;
        segment[6U + 2U * i] = (uint8_t)(scan->parts[i].dc_slot << 4U | scan->parts[i].ac_slot);
    }
    uint8_t *last = segment + 5U + 2U * (size_t)scan->count;
    last[0] = scan->first;
    last[1] = scan->last;
    last[2] = (uint8_t)(scan->high << 4U | scan->low);
    send_segment(b, TIJ_SCAN, segment, 8U + 2U * (size_t)scan->count);
    return put_scan(b, scan);
}

static bool send_next(builder *b, const tij_segments *list, uint32_t *at) {
    static const uint8_t front = 0xFF;
    if (*at == list->count) {
        return false;
    }
    const tij_bytes bytes = list->items[*at].bytes;
    if (list != &b->jpeg->between) {
        send(b, &front, 1U);
    }
    send(b, bytes.data, bytes.size);
    *at += 1U;
    return true;
}

static titellus_status send_part(builder *b, uint32_t marker) {
    bool ok = true;
    if (marker >= TIJ_APP && marker < TIJ_APP + 16) {
        ok = send_next(b, &b->jpeg->apps, &b->apps);
    } else if (marker >= TIJ_RESTART && marker < TIJ_START) {
        const uint8_t bytes[2] = {0xFF, (uint8_t)marker};
        send(b, bytes, sizeof bytes);
    } else {
        switch (marker) {
        case TIJ_FRAME_BASELINE:
        case TIJ_FRAME_EXTENDED:
        case TIJ_FRAME_PROGRESSIVE:
            send_frame(b, marker);
            break;
        case TIJ_HUFFMAN:
            ok = send_huffman(b);
            break;
        case TIJ_QUANT:
            ok = send_quants(b);
            break;
        case TIJ_INTERVAL: {
            uint8_t segment[6];
            put_big(segment + 4, b->jpeg->interval);
            b->has_interval = true;
            send_segment(b, marker, segment, sizeof segment);
            break;
        }
        case TIJ_SCAN:
            return send_scan(b);
        case TIJ_COMMENT:
            ok = send_next(b, &b->jpeg->comments, &b->comments);
            break;
        case TIJ_BETWEEN:
            ok = send_next(b, &b->jpeg->between, &b->between);
            break;
        case TIJ_END: {
            static const uint8_t end[2] = {0xFF, TIJ_END};
            send(b, end, sizeof end);
            send(b, b->jpeg->tail.data, b->jpeg->tail.size);
            break;
        }
        default:
            ok = false;
            break;
        }
    }
    return ok ? TITELLUS_OK : TITELLUS_DAMAGED;
}

titellus_status tij_jpeg_build(tit_guard *guard, const tij_jpeg *jpeg, const tij_sink *sink) {
    static const uint8_t start[2] = {0xFF, TIJ_START};
    builder *b = tit_guard_alloc(guard, 1U, sizeof *b);
    if (b == NULL) {
        return tit_guard_status(guard);
    }
    memset(b, 0, offsetof(builder, kept));
    b->guard = guard;
    b->jpeg = jpeg;
    b->sink = sink;
    send(b, start, sizeof start);
    tit_guard_start(guard, tij_most_scan_blocks(jpeg));
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < jpeg->marker_count && status == TITELLUS_OK; ++i) {
        status = send_part(b, jpeg->markers[i]);
        status = (status == TITELLUS_OK && b->is_full) ? TITELLUS_SINK_FAILED : status;
    }
    tit_guard_free(guard, b);
    return status;
}
