#include "make_jpeg.h"

#include <string.h>

#include "check.h"

enum {
    BLOCK = 64,
    COMPONENTS = 3,
    MOST_CORRECTIONS = 900, /* bits that wait for the end of a run */
    SHORT_CODES = 4, /* of 3 bits, and as many of 4 bits */
    LONG_BITS = 10,
    MOST_RUN = 32767,
};

typedef struct code {
    uint16_t bits;
    uint8_t length;
} code;

typedef struct plane {
    uint32_t columns; /* of blocks, with those that fill up MCUs */
    uint32_t rows;
    uint32_t seen_columns; /* that hold samples */
    uint32_t seen_rows;
    uint32_t across;
    uint32_t down;
    int32_t *blocks;
} plane;

typedef struct maker {
    const jpeg_plan *plan;
    uint32_t random;
    uint8_t *data;
    size_t size;
    size_t room;
    uint64_t bits; /* not yet written, the last one lowest */
    uint32_t bit_count;
    code dc_codes[12];
    code ac_codes[256];
    plane planes[COMPONENTS];
    int32_t last_dc[COMPONENTS];
    uint32_t run; /* of blocks that are empty up to their ends */
    uint8_t corrections[MOST_CORRECTIONS];
    uint32_t correction_count;
} maker;

typedef struct scan {
    uint32_t count; /* of components */
    uint32_t component; /* the first one */
    uint32_t first;
    uint32_t last;
    uint32_t high;
    uint32_t low;
} scan;

static uint32_t next(maker *m) {
    m->random ^= m->random << 13U;
    m->random ^= m->random >> 17U;
    m->random ^= m->random << 5U;
    return m->random;
}

static uint32_t below(maker *m, uint32_t limit) {
    return (next(m) >> 8U) % limit;
}

static void put_byte(maker *m, uint32_t value) {
    if (m->size == m->room) {
        m->room = m->room * 2U + 4096U;
        m->data = realloc(m->data, m->room);
        CHECK(m->data != NULL);
    }
    m->data[m->size++] = (uint8_t)value;
}

static void put_two(maker *m, uint32_t value) {
    put_byte(m, value >> 8U);
    put_byte(m, value & 255U);
}

static void put_text(maker *m, const char *text, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        put_byte(m, (uint8_t)text[i]);
    }
}

static void put_marker(maker *m, uint32_t marker) {
    if (m->plan->has_odd_bytes && below(m, 3U) == 0U) {
        put_byte(m, 0xFFU);
    }
    put_byte(m, 0xFFU);
    put_byte(m, marker);
}

static void put_bits(maker *m, uint32_t bits, uint32_t count) {
    m->bits = m->bits << count | bits;
    m->bit_count += count;
    while (m->bit_count >= 8U) {
        const uint32_t byte = (uint32_t)(m->bits >> (m->bit_count - 8U)) & 255U;
        put_byte(m, byte);
        if (byte == 255U) {
            put_byte(m, 0U);
        }
        m->bit_count -= 8U;
    }
}

static void put_code(maker *m, code c) {
    CHECK(c.length > 0U);
    put_bits(m, c.bits, c.length);
}

static uint32_t width_of(uint32_t value) {
    uint32_t width = 0;
    while (value >> width != 0U) {
        width += 1U;
    }
    return width;
}

static uint32_t size_of(int32_t value) {
    return (uint32_t)((value < 0) ? -value : value);
}

/* The bits behind the code for a number of this width. */
static void put_value(maker *m, int32_t value, uint32_t width) {
    const uint32_t bits = (uint32_t)((value < 0) ? value - 1 : value) & ((1U << width) - 1U);
    put_bits(m, bits, width);
}

static void end_run(maker *m) {
    if (m->run > 0U) {
        const uint32_t width = width_of(m->run) - 1U;
        put_code(m, m->ac_codes[width << 4U]);
        put_bits(m, m->run & ((1U << width) - 1U), width);
        m->run = 0;
    }
    for (uint32_t i = 0; i < m->correction_count; ++i) {
        put_bits(m, m->corrections[i], 1U);
    }
    m->correction_count = 0;
}

static void add_to_run(maker *m) {
    m->run += 1U;
    if (m->run == MOST_RUN || m->correction_count > MOST_CORRECTIONS - BLOCK ||
        (m->plan->has_early_ends && below(m, 5U) == 0U)) {
        end_run(m);
    }
}

static int32_t shifted(int32_t value, uint32_t low) {
    const int32_t size = (int32_t)(size_of(value) >> low);
    return (value < 0) ? -size : size;
}

/* The coefficients of a block for the first time. */
static void put_first(maker *m, const scan *s, uint32_t c, const int32_t *block) {
    uint32_t from = s->first;
    if (from == 0U) {
        const int32_t dc = (int32_t)((uint32_t)(block[0] + 4096) >> s->low) - (4096 >> s->low);
        const int32_t step = dc - m->last_dc[c];
        const uint32_t width = width_of(size_of(step));
        put_code(m, m->dc_codes[width]);
        put_value(m, step, width);
        m->last_dc[c] = dc;
        from = 1U;
    }
    if (s->last == 0U) {
        return;
    }
    uint32_t zeros = 0;
    for (uint32_t k = from; k <= s->last; ++k) {
        const int32_t value = shifted(block[k], s->low);
        if (value == 0) {
            zeros += 1U;
            continue;
        }
        end_run(m);
        for (; zeros > 15U; zeros -= 16U) {
            put_code(m, m->ac_codes[0xF0]);
        }
        const uint32_t width = width_of(size_of(value));
        put_code(m, m->ac_codes[zeros << 4U | width]);
        put_value(m, value, width);
        zeros = 0;
    }
    if (zeros == 0U) {
        return;
    }
    if (m->plan->has_idle_runs && zeros > 16U && below(m, 4U) == 0U) {
        end_run(m);
        put_code(m, m->ac_codes[0xF0]);
    }
    if (m->plan->scans == MADE_PROGRESSIVE) {
        add_to_run(m);
    } else {
        put_code(m, m->ac_codes[0]);
    }
}

/* One more bit of the coefficients of a block. */
static void put_again(maker *m, const scan *s, const int32_t *block) {
    if (s->first == 0U) {
        put_bits(m, (uint32_t)(block[0] + 4096) >> s->low & 1U, 1U);
        return;
    }
    uint32_t end = 0; /* behind the last coefficient that is new */
    for (uint32_t k = s->first; k <= s->last; ++k) {
        end = (size_of(block[k]) >> s->low == 1U) ? k + 1U : end;
    }
    uint32_t zeros = 0;
    uint8_t waiting[BLOCK];
    uint32_t waiting_count = 0;
    for (uint32_t k = s->first; k <= s->last; ++k) {
        const uint32_t size = size_of(block[k]) >> s->low;
        if (size == 0U) {
            zeros += 1U;
        } else if (size > 1U) {
            waiting[waiting_count++] = size & 1U;
        }
        const bool is_new = size == 1U;
        const bool is_full = size == 0U && zeros == 16U && k < end;
        if (is_new || is_full) {
            end_run(m);
            put_code(m, m->ac_codes[is_new ? zeros << 4U | 1U : 0xF0U]);
            if (is_new) {
                put_bits(m, (block[k] < 0) ? 0U : 1U, 1U);
            }
            for (uint32_t i = 0; i < waiting_count; ++i) {
                put_bits(m, waiting[i], 1U);
            }
            waiting_count = 0;
            zeros = 0;
        }
    }
    if (zeros > 0U || waiting_count > 0U) {
        memcpy(m->corrections + m->correction_count, waiting, waiting_count);
        m->correction_count += waiting_count;
        add_to_run(m);
    }
}

static void put_block(maker *m, const scan *s, uint32_t c, uint32_t x, uint32_t y) {
    const plane *p = &m->planes[c];
    const int32_t *block = p->blocks + ((size_t)y * p->columns + x) * BLOCK;
    if (s->high == 0U) {
        put_first(m, s, c, block);
    } else {
        put_again(m, s, block);
    }
}

/* Ends what is coded up to a marker. */
static void fill_byte(maker *m) {
    end_run(m);
    while (m->bit_count % 8U != 0U) {
        put_bits(m, m->plan->has_odd_padding ? below(m, 2U) : 1U, 1U);
    }
}

static void put_scan(maker *m, const scan *s) {
    put_marker(m, 0xDAU);
    put_two(m, 6U + 2U * s->count);
    put_byte(m, s->count);
    for (uint32_t c = s->component; c < s->component + s->count; ++c) {
        put_byte(m, m->plan->is_rgb ? (uint8_t)"RGB"[c] : c + 1U);
        put_byte(m, 0x00U);
    }
    put_byte(m, s->first);
    put_byte(m, s->last);
    put_byte(m, s->high << 4U | s->low);
    memset(m->last_dc, 0, sizeof m->last_dc);
    const plane *p = &m->planes[s->component];
    const bool is_alone = s->count == 1U;
    const uint32_t columns = is_alone ? p->seen_columns : p->columns / p->across;
    const uint32_t rows = is_alone ? p->seen_rows : p->rows / p->down;
    for (uint32_t i = 0; i < columns * rows; ++i) {
        if (m->plan->interval != 0U && i > 0U && i % m->plan->interval == 0U) {
            fill_byte(m);
            put_byte(m, 0xFFU);
            put_byte(m, 0xD0U + (i / m->plan->interval - 1U) % 8U);
            memset(m->last_dc, 0, sizeof m->last_dc);
        }
        const uint32_t x = i % columns;
        const uint32_t y = i / columns;
        for (uint32_t c = s->component; c < s->component + s->count; ++c) {
            const plane *q = &m->planes[c];
            const uint32_t across = is_alone ? 1U : q->across;
            const uint32_t down = is_alone ? 1U : q->down;
            for (uint32_t k = 0; k < across * down; ++k) {
                put_block(m, s, c, x * across + k % across, y * down + k / across);
            }
        }
    }
    fill_byte(m);
}

/* Codes of three and four bits for what is frequent, and long ones for the rest. */
static void put_codes(maker *m) {
    static const uint8_t frequent[2 * SHORT_CODES] = {0x00, 0x01, 0x11, 0x02, 0x03, 0x21, 0x31, 0x12};
    const bool is_progressive = m->plan->scans == MADE_PROGRESSIVE;
    uint8_t symbols[256];
    uint32_t count = 0;
    bool is_listed[256] = {false};
    for (; count < 2U * SHORT_CODES; ++count) {
        symbols[count] = frequent[count];
        is_listed[frequent[count]] = true;
    }
    for (uint32_t i = 0; i < 256U; ++i) {
        const uint32_t width = i & 15U;
        const bool is_run = width == 0U && (i == 0xF0U || is_progressive);
        if (!is_listed[i] && (is_run || (width > 0U && width <= 10U))) {
            symbols[count++] = (uint8_t)i;
        }
    }
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t length = (i < SHORT_CODES) ? 3U : (i < 2U * SHORT_CODES) ? 4U : LONG_BITS;
        const uint32_t before = (i <= SHORT_CODES) ? 3U : (i <= 2U * SHORT_CODES) ? 4U : LONG_BITS;
        value <<= (i > 0U) ? length - before : 0U;
        m->ac_codes[symbols[i]] = (code){.bits = (uint16_t)value, .length = (uint8_t)length};
        value += 1U;
    }
    put_marker(m, 0xC4U);
    put_two(m, 2U + 17U + 12U);
    put_byte(m, 0x00U);
    for (uint32_t n = 1; n <= 16U; ++n) {
        put_byte(m, (n == 4U) ? 12U : 0U);
    }
    for (uint32_t i = 0; i < 12U; ++i) {
        put_byte(m, i);
        m->dc_codes[i] = (code){.bits = (uint16_t)i, .length = 4U};
    }
    put_marker(m, 0xC4U);
    put_two(m, 2U + 17U + count);
    put_byte(m, 0x10U);
    for (uint32_t n = 1; n <= 16U; ++n) {
        put_byte(m, (n == 3U || n == 4U) ? SHORT_CODES : (n == LONG_BITS) ? count - 2U * SHORT_CODES : 0U);
    }
    for (uint32_t i = 0; i < count; ++i) {
        put_byte(m, symbols[i]);
    }
}

static void put_quants(maker *m) {
    const uint32_t tables = (m->plan->shares_quants || m->plan->components == 1U) ? 1U : 2U;
    const uint32_t wide = m->plan->has_wide_quants ? 1U : 0U;
    for (uint32_t t = 0; t < tables; ++t) {
        put_marker(m, 0xDBU);
        put_two(m, 3U + ((uint32_t)BLOCK << wide));
        put_byte(m, wide << 4U | t);
        for (uint32_t i = 0; i < BLOCK; ++i) {
            const uint32_t value = 1U + t + i / 4U + below(m, 5U);
            if (wide == 1U) {
                put_byte(m, value >> 4U);
            }
            put_byte(m, value);
        }
    }
}

static void put_frame(maker *m) {
    const jpeg_plan *plan = m->plan;
    put_marker(m, (plan->scans == MADE_PROGRESSIVE) ? 0xC2U : 0xC0U);
    put_two(m, 8U + 3U * plan->components);
    put_byte(m, 8U);
    put_two(m, plan->height);
    put_two(m, plan->width);
    put_byte(m, plan->components);
    for (uint32_t c = 0; c < plan->components; ++c) {
        put_byte(m, plan->is_rgb ? (uint8_t)"RGB"[c] : c + 1U);
        put_byte(m, m->planes[c].across << 4U | m->planes[c].down);
        put_byte(m, (c == 0U || plan->shares_quants) ? 0U : 1U);
    }
}

static void put_profile(maker *m) {
    enum { SIZE = 3000, PART = 1700, PARTS = 2, HEADER = 128, CURVE = 500, NUMBERS = 700 };
    uint8_t profile[SIZE] = {0};
    profile[2] = SIZE >> 8;
    profile[3] = SIZE & 255;
    memcpy(profile + 12, "mntr", 4);
    memcpy(profile + 16, (m->plan->components == 1U) ? "GRAY" : "RGB ", 4);
    memcpy(profile + 20, "XYZ ", 4);
    memcpy(profile + 36, "acsp", 4);
    for (uint32_t i = HEADER; i < SIZE; ++i) {
        profile[i] = (uint8_t)((i % 256U < 128U) ? i / 9U : below(m, 256U));
    }
    memcpy(profile + CURVE, "curv\0\0\0\0\0\0", 10);
    for (uint32_t i = 0; i <= NUMBERS; ++i) {
        const uint32_t number = (i == 0U) ? NUMBERS : i * i / 8U;
        profile[CURVE + 10U + 2U * i] = (uint8_t)(number >> 8U);
        profile[CURVE + 11U + 2U * i] = (uint8_t)number;
    }
    for (uint32_t i = 0; i < PARTS; ++i) {
        const uint32_t size = (i == 0U) ? PART : SIZE - PART;
        put_marker(m, 0xE2U);
        put_two(m, 16U + size);
        put_text(m, "ICC_PROFILE", 12U);
        put_byte(m, i + 1U);
        put_byte(m, PARTS);
        put_text(m, (const char *)profile + (size_t)i * PART, size);
    }
}

static void put_notes(maker *m) {
    static const char xmp[] = "http://ns.adobe.com/xap/1.0/";
    static const char words[] = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF></rdf:RDF></x:xmpmeta>";
    static const uint8_t exif[] = {'E',  'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0,
                                   0x12, 1,   3,   0,   1, 0, 0,   0,   6,  0, 0, 0, 0, 0, 0, 0};
    put_marker(m, 0xE1U);
    put_two(m, 2U + sizeof exif);
    put_text(m, (const char *)exif, sizeof exif);
    put_marker(m, 0xE1U);
    put_two(m, 2U + sizeof xmp + 9U * (sizeof words - 1U));
    put_text(m, xmp, sizeof xmp);
    for (uint32_t i = 0; i < 9U; ++i) {
        put_text(m, words, sizeof words - 1U);
    }
    put_profile(m);
    put_marker(m, 0xFEU);
    put_two(m, 7U);
    put_text(m, "drawn", 5U);
    put_marker(m, 0xEBU);
    put_two(m, 1002U);
    for (uint32_t i = 0; i < 1000U; ++i) {
        put_byte(m, next(m) >> 8U);
    }
}

/* Coefficients that get rarer and smaller towards the end of a block. Chroma follows luma a little. */
static void draw_planes(maker *m) {
    const jpeg_plan *plan = m->plan;
    const uint32_t mcu_columns = (plan->width + 8U * plan->across - 1U) / (8U * plan->across);
    const uint32_t mcu_rows = (plan->height + 8U * plan->down - 1U) / (8U * plan->down);
    for (uint32_t c = 0; c < plan->components; ++c) {
        plane *p = &m->planes[c];
        p->across = (c == 0U) ? plan->across : (plan->other_across > 0U) ? plan->other_across : 1U;
        p->down = (c == 0U) ? plan->down : (plan->other_down > 0U) ? plan->other_down : 1U;
        p->columns = mcu_columns * p->across;
        p->rows = mcu_rows * p->down;
        const uint32_t width = (plan->width * p->across + plan->across - 1U) / plan->across;
        const uint32_t height = (plan->height * p->down + plan->down - 1U) / plan->down;
        p->seen_columns = (width + 7U) / 8U;
        p->seen_rows = (height + 7U) / 8U;
        p->blocks = calloc((size_t)p->columns * p->rows, BLOCK * sizeof *p->blocks);
        CHECK(p->blocks != NULL);
        int32_t dc = 0;
        for (size_t i = 0; i < (size_t)p->columns * p->rows; ++i) {
            int32_t *block = p->blocks + i * BLOCK;
            dc += (below(m, 40U) == 0U) ? (int32_t)below(m, 2001U) - 1000 : (int32_t)below(m, 21U) - 10;
            dc = (dc < -1000) ? -1000 : (dc > 1000) ? 1000 : dc;
            block[0] = dc;
            const uint32_t chance = below(m, plan->detail + 1U);
            for (uint32_t k = 1; k < BLOCK && chance > 0U; ++k) {
                if (below(m, 8U + k) < chance) {
                    const uint32_t most = (below(m, 60U) == 0U) ? 1023U : 1U + 40U / (k + 1U);
                    const int32_t size = (int32_t)(1U + below(m, most));
                    block[k] = (below(m, 2U) == 0U) ? -size : size;
                }
                if (c > 0U && p->columns == m->planes[0].columns && p->rows == m->planes[0].rows) {
                    block[k] = (block[k] + m->planes[0].blocks[i * BLOCK + k]) / 2;
                }
            }
        }
    }
}

static void put_scans(maker *m) {
    const uint32_t components = m->plan->components;
    if (m->plan->scans == MADE_ONE_SCAN) {
        put_scan(m, &(scan){.count = components, .last = BLOCK - 1U});
        return;
    }
    if (m->plan->scans == MADE_SCAN_FOR_EACH) {
        for (uint32_t c = 0; c < components; ++c) {
            put_scan(m, &(scan){.count = 1U, .component = c, .last = BLOCK - 1U});
        }
        return;
    }
    static const scan steps[] = {{.first = 1, .last = 5, .low = 2},
                                 {.first = 6, .last = 63, .low = 2},
                                 {.first = 1, .last = 63, .high = 2, .low = 1},
                                 {.first = 1, .last = 63, .high = 1}};
    put_scan(m, &(scan){.count = components, .low = 1U});
    for (uint32_t i = 0; i < sizeof steps / sizeof *steps; ++i) {
        for (uint32_t c = 0; c < components; ++c) {
            scan s = steps[i];
            s.count = 1U;
            s.component = c;
            put_scan(m, &s);
        }
        if (i == 1U) {
            put_codes(m);
        }
    }
    put_scan(m, &(scan){.count = components, .high = 1U});
}

uint8_t *make_jpeg(const jpeg_plan *plan, uint32_t seed, size_t *size) {
    maker *m = calloc(1U, sizeof *m);
    CHECK(m != NULL);
    m->plan = plan;
    m->random = seed * 2654435761U | 1U;
    draw_planes(m);
    put_byte(m, 0xFFU);
    put_byte(m, 0xD8U);
    if (plan->has_notes) {
        put_notes(m);
    }
    put_quants(m);
    put_frame(m);
    put_codes(m);
    if (plan->interval != 0U) {
        put_marker(m, 0xDDU);
        put_two(m, 4U);
        put_two(m, plan->interval);
    }
    if (plan->has_odd_bytes) {
        put_text(m, "\0\1odd", 5U);
    }
    put_scans(m);
    put_byte(m, 0xFFU);
    put_byte(m, 0xD9U);
    if (plan->has_odd_bytes) {
        put_text(m, "behind the end", 14U);
    }
    uint8_t *data = m->data;
    *size = m->size;
    for (uint32_t c = 0; c < plan->components; ++c) {
        free(m->planes[c].blocks);
    }
    free(m);
    return data;
}
