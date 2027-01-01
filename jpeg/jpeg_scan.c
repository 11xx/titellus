#include "jpeg_scan.h"

#include <string.h>

#include "cpu.h"

enum {
    COMPLETE = 1 << 6, /* in an entry: the number is there too */
    LENGTH_MASK = COMPLETE - 1,
    SYMBOL_SHIFT = 8,
    VALUE_SHIFT = 16,
    MOST_DC_BITS = 11,
    NO_RUN = -1, /* the block before did not end a run */
    ROWS_AT_ONCE = 16, /* between questions whether to stop */
    ZERO_RUN = 0xF0,
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

/* Bits of a scan, the first one highest. At a marker the data ends, and zeros follow. */
typedef struct bit_source {
    const uint8_t *at;
    const uint8_t *end;
    uint64_t bits;
    uint32_t count;
    uint32_t missing; /* of count, or more when bits behind the end were used */
} bit_source;

static __attribute__((noinline)) bit_source fill_slowly(bit_source in) {
    while (in.count < 56U) {
        uint64_t byte = 0;
        if (in.at < in.end && (in.at[0] != 0xFFU || (in.end - in.at > 1 && in.at[1] == 0U))) {
            byte = in.at[0];
            in.at += (byte == 0xFFU) ? 2 : 1;
        } else {
            in.missing += 8U;
            in.end = in.at;
        }
        in.bits &= ~(UINT64_MAX >> in.count);
        in.bits |= byte << (56U - in.count);
        in.count += 8U;
    }
    return in;
}

/* Afterwards at least 56 bits are there. */
static ALWAYS_INLINE void fill(bit_source *in) {
    if (__builtin_expect(in->end - in->at >= 8, 1)) {
        uint64_t word;
        memcpy(&word, in->at, sizeof word);
        const uint64_t inverse = ~word;
        const uint64_t ones = UINT64_C(0x0101010101010101);
        if (__builtin_expect(((inverse - ones) & word & (ones << 7U)) == 0U, 1)) { /* no byte is 0xFF */
            in->bits |= __builtin_bswap64(word) >> in->count;
            in->at += (63U - in->count) >> 3U;
            in->count |= 56U;
            return;
        }
    }
    *in = fill_slowly(*in);
}

static ALWAYS_INLINE void drop(bit_source *in, uint32_t count) {
    in->bits <<= count;
    in->count -= count;
}

/* From 1 to 16 bits that are there. */
static ALWAYS_INLINE uint32_t take(bit_source *in, uint32_t count) {
    const uint32_t value = (uint32_t)(in->bits >> (64U - count));
    drop(in, count);
    return value;
}

static bool is_overrun(const bit_source *in) {
    return in->missing > in->count;
}

/* The number that these bits stand for: those that begin with 0 are below zero. */
static ALWAYS_INLINE int32_t extend(uint32_t value, uint32_t bits) {
    return (int32_t)value - (int32_t)((value >> (bits - 1U)) == 0U ? (1U << bits) - 1U : 0U);
}

bool tij_decoder_open(const tij_huffman *table, tij_decoder *d) {
    uint32_t code = 0; /* as the first of 16 bits */
    int32_t place = 0;
    memset(d, 0, sizeof *d);
    memcpy(d->symbols, table->symbols, sizeof d->symbols);
    for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n) {
        const uint32_t step = 1U << (TIJ_CODE_LENGTHS - n);
        d->offsets[n] = place - (int32_t)(code >> (TIJ_CODE_LENGTHS - n));
        for (uint32_t i = 0; i < table->counts[n]; ++i, code += step) {
            if (code + step >= 1U << TIJ_CODE_LENGTHS) {
                return false;
            }
            const uint32_t symbol = d->symbols[place++];
            const uint32_t extra = symbol & 15U;
            const uint32_t shift = TIJ_CODE_LENGTHS - TIJ_QUICK_BITS;
            for (uint32_t k = code >> shift; n <= TIJ_QUICK_BITS && k < (code + step) >> shift; ++k) {
                uint32_t entry = symbol << SYMBOL_SHIFT | n;
                if (extra > 0U && n + extra <= TIJ_QUICK_BITS) {
                    const uint32_t raw = k >> (TIJ_QUICK_BITS - n - extra) & ((1U << extra) - 1U);
                    entry =
                        (uint32_t)extend(raw, extra) << VALUE_SHIFT | symbol << SYMBOL_SHIFT | COMPLETE | (n + extra);
                }
                d->quick[k] = entry;
            }
        }
        d->ends[n] = code;
    }
    d->ends[TIJ_CODE_LENGTHS + 1] = UINT32_MAX;
    d->is_set = true;
    return true;
}

/* An entry like those of the table for a code that is too long for it, or 0 when there is no such code. */
static __attribute__((noinline)) uint32_t find_slowly(const tij_decoder *d, uint64_t bits) {
    const uint32_t code = (uint32_t)(bits >> 48U);
    uint32_t n = TIJ_QUICK_BITS + 1;
    while (code >= d->ends[n]) {
        n += 1U;
    }
    if (n > TIJ_CODE_LENGTHS) {
        return 0U;
    }
    const uint32_t place = (uint32_t)((int32_t)(code >> (TIJ_CODE_LENGTHS - n)) + d->offsets[n]);
    return (uint32_t)d->symbols[place & 255U] << SYMBOL_SHIFT | n;
}

static ALWAYS_INLINE uint32_t find(const tij_decoder *d, const bit_source *in) {
    const uint32_t entry = d->quick[in->bits >> (64U - TIJ_QUICK_BITS)];
    return __builtin_expect(entry != 0U, 1) ? entry : find_slowly(d, in->bits);
}

/* What goes on from block to block. */
typedef struct scan_state {
    bit_source in;
    int32_t last_dc[TIJ_COMPONENTS];
    int32_t run; /* blocks without anything new that are still to come, or NO_RUN */
    uint32_t block; /* the number of this one in the scan */
    bool restarts_run; /* found out for the block: a run begins where the one before could have gone on */
    uint32_t idle; /* and runs of zeros in front of its end */
} scan_state;

/* Reads the difference of a DC. False when there is no such code. */
static ALWAYS_INLINE bool read_dc(scan_state *s, const tij_decoder *d, uint32_t part, uint32_t low, int16_t *block) {
    const uint32_t entry = find(d, &s->in);
    const uint32_t bits = entry >> SYMBOL_SHIFT & 0xFFU;
    if (entry == 0U || bits > MOST_DC_BITS) {
        return false;
    }
    drop(&s->in, entry & LENGTH_MASK);
    if ((entry & COMPLETE) != 0U) {
        s->last_dc[part] += (int32_t)entry >> VALUE_SHIFT;
    } else if (bits > 0U) {
        s->last_dc[part] += extend(take(&s->in, bits), bits);
    }
    const int32_t value = s->last_dc[part] * (1 << low);
    block[0] = (int16_t)value;
    return value >= -TIJ_MOST_VALUE && value <= TIJ_MOST_VALUE;
}

/* Reads a whole block of a baseline scan. */
static ALWAYS_INLINE bool read_block(scan_state *s, const tij_decoder *dc, const tij_decoder *ac, uint32_t part,
                                     int16_t *block) {
    fill(&s->in);
    if (!read_dc(s, dc, part, 0U, block)) {
        return false;
    }
    s->idle = 0;
    for (uint32_t k = 1; k < TIJ_COEFFICIENTS;) {
        fill(&s->in);
        uint32_t entry = find(ac, &s->in);
        if (__builtin_expect((entry & COMPLETE) != 0U, 1)) {
            drop(&s->in, entry & LENGTH_MASK);
            k += entry >> (SYMBOL_SHIFT + 4) & 15U;
            block[k & 63U] = (int16_t)(entry >> VALUE_SHIFT);
            k += 1U;
            s->idle = 0;
            if (k > TIJ_COEFFICIENTS) {
                return false;
            }
            entry = find(ac, &s->in); /* enough bits are left for a second one */
            if ((entry & COMPLETE) == 0U || k == TIJ_COEFFICIENTS) {
                continue;
            }
            drop(&s->in, entry & LENGTH_MASK);
            k += entry >> (SYMBOL_SHIFT + 4) & 15U;
            block[k & 63U] = (int16_t)(entry >> VALUE_SHIFT);
            k += 1U;
            if (k > TIJ_COEFFICIENTS) {
                return false;
            }
            continue;
        }
        if (entry == 0U) {
            return false;
        }
        drop(&s->in, entry & LENGTH_MASK);
        const uint32_t symbol = entry >> SYMBOL_SHIFT & 0xFFU;
        const uint32_t bits = symbol & 15U;
        if (bits > 0U) {
            k += symbol >> 4U;
            if (bits > MOST_DC_BITS || k >= TIJ_COEFFICIENTS) {
                return false;
            }
            block[k++] = (int16_t)extend(take(&s->in, bits), bits);
            s->idle = 0;
        } else if (symbol == ZERO_RUN) {
            k += 16U;
            s->idle += 1U;
            if (k > TIJ_COEFFICIENTS) {
                return false;
            }
        } else {
            return symbol == 0U;
        }
    }
    return true;
}

/* Starts a run of blocks without anything new, with the one at hand. */
static ALWAYS_INLINE bool begin_run(scan_state *s, uint32_t symbol, bool allowed, bool is_first) {
    const uint32_t bits = symbol >> 4U;
    s->restarts_run = allowed && is_first && s->run == 0;
    s->run = 1 << bits;
    if (bits > 0U) {
        s->run += (int32_t)take(&s->in, bits);
    }
    return allowed || bits == 0U;
}

/* Reads the first bits of the coefficients of a block of a progressive scan. */
static ALWAYS_INLINE bool read_first(scan_state *s, const tij_scan *scan, const tij_decoder *dc, const tij_decoder *ac,
                                     uint32_t part, int16_t *block) {
    const uint32_t low = scan->low;
    const uint32_t last = scan->last;
    uint32_t k = scan->first;
    fill(&s->in);
    if (k == 0U) {
        if (!read_dc(s, dc, part, low, block)) {
            return false;
        }
        k = 1;
    }
    if (k > last) {
        return true;
    }
    if (s->run > 0) {
        s->run -= 1;
        return true;
    }
    s->idle = 0;
    while (k <= last) {
        fill(&s->in);
        const uint32_t entry = find(ac, &s->in);
        const uint32_t symbol = entry >> SYMBOL_SHIFT & 0xFFU;
        const uint32_t bits = symbol & 15U;
        if (entry == 0U) {
            return false;
        }
        drop(&s->in, entry & LENGTH_MASK);
        if (bits > 0U) {
            k += symbol >> 4U;
            if (k > last || bits + low > MOST_DC_BITS) {
                return false;
            }
            const int32_t value =
                ((entry & COMPLETE) != 0U) ? (int32_t)entry >> VALUE_SHIFT : extend(take(&s->in, bits), bits);
            block[k++] = (int16_t)(value * (1 << low));
            s->idle = 0;
        } else if (symbol == ZERO_RUN) {
            k += 16U;
            s->idle += 1U;
        } else if (!begin_run(s, symbol, scan->first > 0U, k == scan->first)) {
            return false;
        } else {
            break;
        }
    }
    s->run -= 1;
    return true;
}

/* Reads one more bit of a coefficient that is not zero. */
static ALWAYS_INLINE void refine(bit_source *in, int16_t *value, int32_t bit) {
    fill(in);
    if (take(in, 1U) != 0U && (*value & bit) == 0) {
        *value = (int16_t)(*value + ((*value > 0) ? bit : -bit));
    }
}

/* Reads one more bit of all coefficients of a block. */
static bool read_more(scan_state *s, const tij_scan *scan, const tij_decoder *ac, int16_t *block) {
    const int32_t bit = 1 << scan->low;
    const uint32_t last = scan->last;
    uint32_t k = scan->first;
    fill(&s->in);
    if (k == 0U) {
        block[0] = (int16_t)(block[0] | (int32_t)take(&s->in, 1U) * bit);
        k = 1;
    }
    if (k > last) {
        return true;
    }
    bool ends_idle = false;
    while (s->run <= 0 && k <= last) {
        fill(&s->in);
        const uint32_t entry = find(ac, &s->in);
        const uint32_t symbol = entry >> SYMBOL_SHIFT & 0xFFU;
        if (entry == 0U || (symbol & 15U) > 1U) {
            return false;
        }
        if ((symbol & 15U) == 0U && symbol != ZERO_RUN) {
            drop(&s->in, entry & LENGTH_MASK);
            if (!begin_run(s, symbol, scan->first > 0U, k == scan->first)) {
                return false;
            }
            break;
        }
        int32_t value = 0;
        if (symbol == ZERO_RUN) {
            drop(&s->in, entry & LENGTH_MASK);
            ends_idle = true;
        } else {
            drop(&s->in, (entry & LENGTH_MASK) - (((entry & COMPLETE) != 0U) ? 1U : 0U));
            value = (take(&s->in, 1U) != 0U) ? bit : -bit;
            ends_idle = false;
        }
        uint32_t zeros = symbol >> 4U;
        for (; k <= last; ++k) {
            if (block[k] != 0) {
                refine(&s->in, &block[k], bit);
            } else if (zeros-- == 0U) {
                break;
            }
        }
        if (value != 0) {
            if (k > last) {
                return false;
            }
            block[k] = (int16_t)value;
        }
        k += 1U;
    }
    if (ends_idle) {
        return false; /* a run of zeros in front of the end cannot be told from none */
    }
    if (s->run > 0) {
        for (; k <= last; ++k) {
            if (block[k] != 0) {
                refine(&s->in, &block[k], bit);
            }
        }
    }
    s->run -= 1;
    return true;
}

/* What a scan reads from and writes to. */
typedef struct scan_job {
    tit_guard *guard;
    tij_jpeg *jpeg;
    tij_scan *scan;
    const tij_decoder *dc[TIJ_COMPONENTS];
    const tij_decoder *ac[TIJ_COMPONENTS];
    scan_state state;
    bool has_fill; /* bytes before a restart that belong to nothing, which a JPEG XL file has no place for */
} scan_job;

/* Keeps the bits that fill up the last byte, if one of them is not set. */
static bool keep_padding(scan_job *job) {
    bit_source *in = &job->state.in;
    tij_jpeg *j = job->jpeg;
    const uint32_t count = in->count & 7U;
    const uint32_t bits = (count > 0U) ? take(in, count) : 0U;
    if (is_overrun(in)) {
        tit_guard_fail(job->guard, TITELLUS_CUT_OFF);
        return false;
    }
    const uint32_t had = j->padding_count;
    if (j->padding == NULL && bits == (1U << count) - 1U) {
        j->padding_count = (had + count <= TIJ_MOST_PADDING) ? had + count : TIJ_MOST_PADDING + 1U;
        return true;
    }
    if (had + count > TIJ_MOST_PADDING) {
        tit_guard_fail(job->guard, TITELLUS_UNSUPPORTED);
        return false;
    }
    if (had + count > j->padding_room || j->padding == NULL) {
        const uint32_t room = had + had / 2U + 64U;
        uint8_t *grown = tit_guard_grow(job->guard, j->padding, room, 1U);
        if (grown == NULL) {
            return false;
        }
        if (j->padding == NULL) {
            memset(grown, 1, had);
        }
        j->padding = grown;
        j->padding_room = room;
    }
    for (uint32_t i = 0; i < count; ++i) {
        j->padding[had + i] = (uint8_t)(bits >> (count - 1U - i) & 1U);
    }
    j->padding_count += count;
    return true;
}

/* The first byte that was not used, once whole bytes are left. */
static const uint8_t *place_of(const bit_source *in) {
    const uint8_t *at = in->at;
    for (uint32_t left = (in->count - in->missing) / 8U; left > 0U; --left) {
        at -= (at[-1] == 0U && at[-2] == 0xFFU) ? 2 : 1;
    }
    return at;
}

/* Goes over a restart marker, which has to be the next of the eight. */
static bool restart(scan_job *job, uint32_t number, const uint8_t *end) {
    scan_state *s = &job->state;
    if (s->run > 0 || !keep_padding(job)) {
        return false;
    }
    const uint8_t *at = place_of(&s->in);
    if (end - at < 2 || at[0] != 0xFFU || at[1] != TIJ_RESTART + number % 8U) {
        job->has_fill = end - at >= 2 && at[0] == 0xFFU && at[1] == 0xFFU;
        return false;
    }
    s->in = (bit_source){.at = at + 2, .end = end};
    memset(s->last_dc, 0, sizeof s->last_dc);
    s->run = NO_RUN;
    return true;
}

/* Notes what cannot be seen in the coefficients of a block. */
static bool note(scan_job *job) {
    tij_scan *scan = job->scan;
    const scan_state *s = &job->state;
    if (s->restarts_run) {
        if (!tij_grow(job->guard, (void **)&scan->breaks, &scan->break_room, scan->break_count, sizeof *scan->breaks)) {
            return false;
        }
        scan->breaks[scan->break_count++] = s->block;
    }
    if (s->idle > 0U) {
        if (!tij_grow(job->guard, (void **)&scan->idle, &scan->idle_room, scan->idle_count, sizeof *scan->idle)) {
            return false;
        }
        scan->idle[scan->idle_count++] = (tij_idle_runs){.block = s->block, .count = s->idle};
    }
    return true;
}

typedef enum scan_kind {
    SCAN_WHOLE,
    SCAN_FIRST_BITS,
    SCAN_MORE_BITS,
} scan_kind;

static ALWAYS_INLINE bool read_any(scan_job *job, scan_kind kind, uint32_t part, int16_t *block) {
    scan_state *s = &job->state;
    bool ok;
    if (kind == SCAN_WHOLE) {
        ok = read_block(s, job->dc[part], job->ac[part], part, block);
    } else {
        s->restarts_run = false;
        s->idle = 0;
        ok = (kind == SCAN_FIRST_BITS) ? read_first(s, job->scan, job->dc[part], job->ac[part], part, block)
                                       : read_more(s, job->scan, job->ac[part], block);
    }
    if (__builtin_expect(!ok, 0)) {
        return false;
    }
    if (__builtin_expect(s->idle > 0U || (kind != SCAN_WHOLE && s->restarts_run), 0) && !note(job)) {
        return false;
    }
    s->block += 1U;
    return true;
}

/* Reads the MCUs of a row from one column up to another. */
static ALWAYS_INLINE bool read_mcus(scan_job *job, scan_kind kind, uint32_t y, uint32_t from, uint32_t to) {
    const tij_scan *scan = job->scan;
    for (uint32_t x = from; x < to; ++x) {
        for (uint32_t i = 0; i < scan->count; ++i) {
            const tij_component *c = &job->jpeg->components[scan->parts[i].component];
            const uint32_t across = (scan->count > 1U) ? c->across : 1U;
            const uint32_t down = (scan->count > 1U) ? c->down : 1U;
            for (uint32_t v = 0; v < down; ++v) {
                int16_t *row = c->blocks + ((size_t)(y * down + v) * c->columns + (size_t)x * across) * 64U;
                for (uint32_t h = 0; h < across; ++h) {
                    if (!read_any(job, kind, i, row + (size_t)h * 64U)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static __attribute__((noinline)) bool read_whole(scan_job *job, uint32_t y, uint32_t from, uint32_t to) {
    return read_mcus(job, SCAN_WHOLE, y, from, to);
}

static __attribute__((noinline)) bool read_first_bits(scan_job *job, uint32_t y, uint32_t from, uint32_t to) {
    return read_mcus(job, SCAN_FIRST_BITS, y, from, to);
}

static __attribute__((noinline)) bool read_more_bits(scan_job *job, uint32_t y, uint32_t from, uint32_t to) {
    return read_mcus(job, SCAN_MORE_BITS, y, from, to);
}

#if TIT_X86
TIT_AVX2 static bool read_whole_avx2(scan_job *job, uint32_t y, uint32_t from, uint32_t to) {
    return read_mcus(job, SCAN_WHOLE, y, from, to);
}

TIT_AVX2 static bool read_first_bits_avx2(scan_job *job, uint32_t y, uint32_t from, uint32_t to) {
    return read_mcus(job, SCAN_FIRST_BITS, y, from, to);
}
#endif

typedef bool (*read_part)(scan_job *job, uint32_t y, uint32_t from, uint32_t to);

static read_part pick_whole(void) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return read_whole_avx2;
    }
#endif
    return read_whole;
}

static read_part pick_first_bits(void) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return read_first_bits_avx2;
    }
#endif
    return read_first_bits;
}

/* What to say when a scan could not be read. */
static titellus_status fault(scan_job *job) {
    const titellus_status status = tit_guard_status(job->guard);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (job->has_fill) {
        return TITELLUS_UNSUPPORTED;
    }
    return is_overrun(&job->state.in) ? TITELLUS_CUT_OFF : TITELLUS_DAMAGED;
}

static titellus_status read_rows(scan_job *job, const uint8_t *end) {
    const tij_scan_shape shape = tij_scan_shape_of(job->jpeg, job->scan);
    const uint32_t interval = job->jpeg->interval;
    uint32_t left = interval;
    uint32_t restarts = 0;
    for (uint32_t y = 0; y < shape.rows; ++y) {
        for (uint32_t x = 0; x < shape.columns;) {
            uint32_t to = shape.columns;
            if (interval > 0U) {
                if (left == 0U) {
                    if (!restart(job, restarts++, end)) {
                        return fault(job);
                    }
                    left = interval;
                }
                to = (left < to - x) ? x + left : to;
                left -= to - x;
            }
            bool ok;
            if (job->scan->high > 0U) {
                ok = read_more_bits(job, y, x, to);
            } else if (job->dc[0] != NULL && job->scan->last == TIJ_COEFFICIENTS - 1U && job->scan->low == 0U) {
                ok = pick_whole()(job, y, x, to);
            } else {
                ok = pick_first_bits()(job, y, x, to);
            }
            if (!ok || is_overrun(&job->state.in)) {
                return fault(job);
            }
            x = to;
        }
        if (y % ROWS_AT_ONCE == 0U && !tit_guard_spend(job->guard, 0U)) {
            return tit_guard_status(job->guard);
        }
    }
    return (job->state.run > 0) ? TITELLUS_DAMAGED : TITELLUS_OK;
}

titellus_status tij_scan_read(tit_guard *guard, tij_jpeg *jpeg, const tij_decoders *decoders, const uint8_t *data,
                              size_t size, size_t *at) {
    scan_job job = {.guard = guard, .jpeg = jpeg, .scan = &jpeg->scans[jpeg->scan_count - 1U]};
    const tij_scan *scan = job.scan;
    for (uint32_t i = 0; i < scan->count; ++i) {
        const tij_decoder *dc = &decoders->dc[scan->parts[i].dc_slot];
        const tij_decoder *ac = &decoders->ac[scan->parts[i].ac_slot];
        if ((scan->first == 0U && scan->high == 0U && !dc->is_set) || (scan->last > 0U && !ac->is_set)) {
            return TITELLUS_DAMAGED;
        }
        job.dc[i] = (scan->first == 0U) ? dc : NULL;
        job.ac[i] = ac;
    }
    job.state.in = (bit_source){.at = data + *at, .end = data + size};
    job.state.run = NO_RUN;
    if (!tit_guard_spend(guard, tij_scan_blocks(jpeg, scan))) {
        return tit_guard_status(guard);
    }
    const titellus_status status = read_rows(&job, data + size);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!keep_padding(&job)) {
        return tit_guard_status(guard);
    }
    *at = (size_t)(place_of(&job.state.in) - data);
    return TITELLUS_OK;
}
