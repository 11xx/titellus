#include "read_pairs.h"

#include "frame.h"

#if TIT_VECTORS

enum {
    LANES = TIT_MOST_LANES,
    TAKEN = 8, /* streams that numbers are taken from by turns */
    STEP = 3, /* numbers that fit into what one look at a stream gives */
    RUN = 16 * STEP, /* numbers of a stream that are taken before others are finished */
    ROW_BYTES = TIT_MAX_GROUP_DIM * 3 + 64, /* that a row takes at most, and what is read beyond it */
    SIDES = 1, /* columns in front of a row */
    BEHIND = 20, /* and behind it, which may be read and written */
    LEVEL_BITS = 3, /* of a sample of the first channel as it is kept, below the sample itself */
    LARGEST = 510, /* samples up to this size keep the gradient within 16 bits */
    CHANNELS = 3,
    KEPT_ROWS = 3, /* of the first channel; two of each other one */
};

/* A stream, and the place of its next bit. */
typedef struct pair_stream {
    const uint8_t *data;
    size_t place;
} pair_stream;

typedef struct lane_words {
    uint16_t of[LANES];
} __attribute__((aligned(32))) lane_words;

/* Levels of sizes, from tables for their lowest four bits and for those above. */
typedef struct level_tables {
    uint8_t low[16];
    uint8_t high[16];
} level_tables;

struct tit_pairs_work {
    const tit_pairs_plan *plan;
    tit_guard *guard;
    pair_stream streams[LANES];
    size_t ends[LANES]; /* in bits */
    uint32_t widths[LANES];
    uint32_t heights[LANES]; /* 0 for a lane without a group, or one that is lost */
    lane_words largest; /* size of a sample; more than LARGEST for what is broken or left to the general way */
    uint32_t width; /* of the widest group */
    uint32_t height;
    size_t stride; /* numbers from one row to the next */
    level_tables slopes;
    level_tables errors;
    uint8_t *spare; /* a row of zeros, and copies of streams that end near the end of the file */
    int16_t *kept; /* the first channel, with the levels of pairs */
    int16_t *rows; /* at work */
    tit_other_pairs *others;
    uint32_t places[LANES * RUN] __attribute__((aligned(64))); /* where the codes of a run begin in their table */
    uint32_t taken[2 * LANES * RUN] __attribute__((aligned(64))); /* entries of all lanes, then the bits of each */
};

/* What is left of a stream, with a bit above it that tells how much has been taken. */
TIT_LANE_INLINE uint64_t look(const pair_stream *s) {
    uint64_t word;
    memcpy(&word, s->data + (s->place >> 3U), sizeof word);
    return word >> (s->place & 7U) | UINT64_C(1) << 63U;
}

/* Only takes the bits out. What they say is worked out for all lanes at once. */
TIT_LANE_INLINE void take(uint64_t words[TAKEN], const uint32_t *table, uint32_t bits, const uint32_t *places,
                          uint32_t *taken) {
#pragma GCC unroll 8
    for (uint32_t i = 0; i < TAKEN; ++i) {
        const uint32_t entry = table[places[i] + _bzhi_u32((uint32_t)words[i], bits)];
        taken[i] = entry;
        taken[i + LANES] = (uint32_t)words[i];
        words[i] >>= entry & 63U;
    }
}

/* Takes some numbers from each of a few streams. */
TIT_LANE_INLINE void take_step(pair_stream *streams, const uint32_t *table, uint32_t bits, const uint32_t *places,
                               uint32_t *taken, uint32_t count) {
    uint64_t words[TAKEN];
#pragma GCC unroll 8
    for (uint32_t i = 0; i < TAKEN; ++i) {
        words[i] = look(&streams[i]);
    }
#pragma GCC unroll 3
    for (uint32_t x = 0; x < count; ++x) {
        take(words, table, bits, places + (size_t)x * LANES, taken + 2U * (size_t)x * LANES);
    }
#pragma GCC unroll 8
    for (uint32_t i = 0; i < TAKEN; ++i) {
        streams[i].place += _lzcnt_u64(words[i]);
    }
}

/*
 * The streams go in two halves, as many words as there are registers for. While the numbers of one half wait for each
 * other, the processor is busy with the other one.
 */
TIT_LANE_INLINE void take_run(pair_stream *streams, const uint32_t *table, uint32_t bits, const uint32_t *places,
                              uint32_t *taken, uint32_t count, bool both) {
    uint32_t x = 0;
    for (; x + STEP <= count; x += STEP) {
        take_step(streams, table, bits, places, taken, STEP);
        if (both) {
            take_step(streams + TAKEN, table, bits, places + TAKEN, taken + TAKEN, STEP);
        }
        places += (size_t)STEP * LANES;
        taken += 2U * (size_t)STEP * LANES;
    }
    for (; x < count; ++x) {
        take_step(streams, table, bits, places, taken, 1U);
        if (both) {
            take_step(streams + TAKEN, table, bits, places + TAKEN, taken + TAKEN, 1U);
        }
        places += LANES;
        taken += 2U * (size_t)LANES;
    }
}

TIT_AVX2 static __attribute__((noinline)) void take_first(pair_stream *streams, const uint32_t *table,
                                                          const uint32_t *places, uint32_t *taken, uint32_t count,
                                                          bool both) {
    take_run(streams, table, TIT_FIRST_BITS, places, taken, count, both);
}

TIT_AVX2 static __attribute__((noinline)) void take_pairs(pair_stream *streams, const uint32_t *table,
                                                          const uint32_t *places, uint32_t *taken, uint32_t count,
                                                          bool both) {
    take_run(streams, table, TIT_PAIR_CODE_LOOK, places, taken, count, both);
}

TIT_LANE_INLINE __m256i load(const void *from) {
    return _mm256_loadu_si256((const __m256i *)from);
}

TIT_LANE_INLINE void store(void *to, __m256i v) {
    _mm256_storeu_si256((__m256i *)to, v);
}

TIT_LANE_INLINE void store_places(uint32_t *to, __m256i v) {
    store(to, _mm256_cvtepu16_epi32(_mm256_castsi256_si128(v)));
    store(to + TIT_LANES, _mm256_cvtepu16_epi32(_mm256_extracti128_si256(v, 1)));
}

TIT_LANE_INLINE __m256i gap(__m256i a, __m256i b) {
    return _mm256_abs_epi16(_mm256_sub_epi16(a, b));
}

static uint8_t level_of(uint32_t size, const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    uint8_t level = 0;
    for (uint32_t i = 0; i < TIT_PAIR_LEVELS - 1U; ++i) {
        level = (uint8_t)(level + (size > limits[i] ? 1U : 0U));
    }
    return level;
}

/* Works for limits that are below 16, or 1 below a multiple of that, up to 31. */
static void fill_levels(level_tables *t, const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    for (uint32_t i = 0; i < 16U; ++i) {
        t->low[i] = level_of(i, limits);
        t->high[i] = (i == 0U) ? 0U : level_of(i * 16U, limits);
    }
}

TIT_LANE_INLINE __m256i broadcast(const void *from) {
    return _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)from));
}

/* Where the codes of the first channel begin, from the rows above. */
TIT_AVX2 static __attribute__((noinline)) void find_places(uint32_t *places, const level_tables *levels,
                                                           const int16_t *up, const int16_t *over, uint32_t count) {
    const __m256i low = broadcast(levels->low);
    const __m256i high = broadcast(levels->high);
    const __m256i nibble = _mm256_set1_epi16(15);
    const __m256i top = _mm256_set1_epi16(32);
    const __m256i unused = _mm256_set1_epi16((int16_t)0x8000); /* nothing, for the upper half of each number */
    __m256i here = load(up);
    __m256i before = gap(load(up - LANES), here);
    for (uint32_t x = 0; x < count; ++x) {
        const __m256i next = load(up + LANES);
        const __m256i behind = gap(here, next);
        const __m256i sizes =
            _mm256_min_epi16(_mm256_max_epi16(_mm256_max_epi16(before, behind), gap(here, load(over))), top);
        const __m256i a = _mm256_shuffle_epi8(low, _mm256_or_si256(_mm256_and_si256(sizes, nibble), unused));
        const __m256i b = _mm256_shuffle_epi8(high, _mm256_or_si256(_mm256_srli_epi16(sizes, 4), unused));
        store_places(places, _mm256_slli_epi16(_mm256_max_epi16(a, b), TIT_FIRST_BITS));
        before = behind;
        here = next;
        up += LANES;
        over += LANES;
        places += LANES;
    }
}

/* A sample of each lane from the ones around it. */
TIT_LANE_INLINE __m256i add_gradient(__m256i change, __m256i left, __m256i up, __m256i corner) {
    const __m256i sloped = _mm256_sub_epi16(_mm256_add_epi16(left, up), corner);
    const __m256i low = _mm256_min_epi16(left, up);
    const __m256i high = _mm256_max_epi16(left, up);
    return _mm256_add_epi16(change, _mm256_max_epi16(low, _mm256_min_epi16(high, sloped)));
}

/* The raw bits of eight numbers: those behind the code, out of more that were taken from the stream. */
TIT_LANE_INLINE __m256i raw_bits(__m256i entries, __m256i bits) {
    const __m256i all = _mm256_and_si256(entries, _mm256_set1_epi32(TIT_ENTRY_BITS_MASK));
    const __m256i code =
        _mm256_and_si256(_mm256_srli_epi32(entries, TIT_ENTRY_CODE_SHIFT), _mm256_set1_epi32(TIT_ENTRY_CODE_MASK));
    const __m256i rest = _mm256_sllv_epi32(_mm256_set1_epi32(-1), all);
    return _mm256_srlv_epi32(_mm256_andnot_si256(rest, bits), code);
}

TIT_LANE_INLINE __m256i finish_numbers(const uint32_t *taken) {
    const __m256i entries = load(taken);
    return _mm256_add_epi32(raw_bits(entries, load(taken + LANES)), _mm256_srli_epi32(entries, TIT_ENTRY_BASE_SHIFT));
}

/* The columns of a row that are read in one go, and which lanes have them. */
typedef struct pair_run {
    uint32_t from;
    uint32_t count;
    bool both; /* halves of the lanes are at work */
    __m256i active;
} pair_run;

/* Samples of the first channel, which are also kept with the level that they give to pairs. */
TIT_AVX2 static __attribute__((noinline)) void finish_first(tit_pairs_work *w, int16_t *row, const int16_t *up,
                                                            int16_t *kept, const pair_run *run) {
    const __m256i levels = broadcast(w->errors.low);
    const __m256i one = _mm256_set1_epi16(1);
    const __m256i top = _mm256_set1_epi16(15);
    const __m256i unused = _mm256_set1_epi16((int16_t)0x8000);
    const uint32_t *taken = w->taken;
    __m256i largest = load(w->largest.of);
    __m256i left = load(row - LANES);
    __m256i corner = load(up - LANES);
    for (uint32_t x = 0; x < run->count; ++x) {
        const __m256i mixed = _mm256_packus_epi32(finish_numbers(taken), finish_numbers(taken + TIT_LANES));
        const __m256i numbers = _mm256_and_si256(_mm256_permute4x64_epi64(mixed, 0xD8), run->active);
        const __m256i sizes = _mm256_srli_epi16(_mm256_add_epi16(numbers, one), 1);
        const __m256i signs = _mm256_sub_epi16(_mm256_setzero_si256(), _mm256_and_si256(numbers, one));
        const __m256i change = _mm256_xor_si256(_mm256_srli_epi16(numbers, 1), signs);
        const __m256i level = _mm256_shuffle_epi8(levels, _mm256_or_si256(_mm256_min_epi16(sizes, top), unused));
        const __m256i above = load(up);
        left = add_gradient(change, left, above, corner);
        corner = above;
        largest = _mm256_max_epi16(largest, _mm256_abs_epi16(left));
        store(row, left);
        store(kept, _mm256_or_si256(_mm256_slli_epi16(left, LEVEL_BITS), level));
        taken += 2U * (size_t)LANES;
        row += LANES;
        up += LANES;
        kept += LANES;
    }
    store(w->largest.of, largest);
}

/* Pairs that the groups list, for lanes that have a bit in hits. */
TIT_AVX2 static __attribute__((noinline)) __m256i look_up_others(tit_pairs_work *w, const uint32_t *taken,
                                                                 uint32_t first, uint32_t hits, __m256i pairs) {
    uint32_t of[TIT_LANES];
    store(of, pairs);
    for (; hits != 0U; hits &= hits - 1U) {
        const uint32_t i = (uint32_t)__builtin_ctz(hits);
        const uint32_t entry = taken[i];
        const uint32_t bits = _bzhi_u32(taken[i + LANES], entry);
        const uint32_t raw = bits >> (entry >> TIT_ENTRY_CODE_SHIFT & TIT_ENTRY_CODE_MASK);
        const uint32_t place = (entry >> TIT_ENTRY_BASE_SHIFT) + raw;
        const bool is_there = place < w->plan->listed - TIT_PAIRS;
        of[i] = is_there ? w->others[first + i].of[place] : 0U;
        w->largest.of[first + i] = is_there ? w->largest.of[first + i] : (uint16_t)INT16_MAX;
    }
    return load(of);
}

/* Both differences of eight lanes, the first one in the lower half of each number. */
TIT_LANE_INLINE __m256i finish_pairs(tit_pairs_work *w, const uint32_t *taken, uint32_t first, uint32_t active) {
    const __m256i masks =
        _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 1, 3, 7, 15, 31, 63, 127, 0, 0, 0, 0, 0, 0, 0, 0));
    const __m256i bases = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(-1, 2, -1, 3, -1, 6, -1, 7, -1, 10, -1, 11, -1, 14, -1, 15)); /* to be shifted down with signs */
    const __m256i entries = load(taken);
    const __m256i raw = raw_bits(entries, load(taken + LANES));
    const __m256i widths = _mm256_and_si256(_mm256_srli_epi32(entries, TIT_ENTRY_WIDTH_SHIFT), _mm256_set1_epi32(7));
    const __m256i mask = _mm256_shuffle_epi8(masks, _mm256_or_si256(widths, _mm256_set1_epi32((int32_t)0x80808000U)));
    const __m256i within =
        _mm256_or_si256(_mm256_and_si256(raw, mask), _mm256_slli_epi32(_mm256_srlv_epi32(raw, widths), 16));
    const __m256i pairs = _mm256_add_epi16(_mm256_srai_epi16(_mm256_shuffle_epi8(entries, bases), 8), within);
    const uint32_t hits = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_slli_epi32(entries, 16))) & active;
    return __builtin_expect(hits != 0U, 0) ? look_up_others(w, taken, first, hits, pairs) : pairs;
}

/* The rows of both other channels, from what they are off their gradients. */
TIT_AVX2 static __attribute__((noinline)) void finish_others(tit_pairs_work *w, int16_t *const rows[2],
                                                             const int16_t *const ups[2], const pair_run *run) {
    const __m256i halves =
        _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, 2, 3, 6, 7, 10, 11, 14, 15));
    const uint32_t *taken = w->taken;
    const __m128i narrow =
        _mm_packs_epi16(_mm256_castsi256_si128(run->active), _mm256_extracti128_si256(run->active, 1));
    const uint32_t active = (uint32_t)_mm_movemask_epi8(narrow);
    __m256i seen = _mm256_setzero_si256();
    __m256i left[2];
    __m256i corner[2];
    for (uint32_t k = 0; k < 2U; ++k) {
        left[k] = load(rows[k] - LANES);
        corner[k] = load(ups[k] - LANES);
    }
    for (size_t at = 0; at < (size_t)run->count * LANES; at += LANES) {
        const __m256i low = finish_pairs(w, taken, 0U, active & UINT8_MAX);
        const __m256i high = finish_pairs(w, taken + TIT_LANES, TIT_LANES, active >> TIT_LANES);
        const __m256i a = _mm256_permute4x64_epi64(_mm256_shuffle_epi8(low, halves), 0xD8);
        const __m256i b = _mm256_permute4x64_epi64(_mm256_shuffle_epi8(high, halves), 0xD8);
        const __m256i changes[2] = {_mm256_permute2x128_si256(a, b, 0x20), _mm256_permute2x128_si256(a, b, 0x31)};
        for (uint32_t k = 0; k < 2U; ++k) {
            const __m256i above = load(ups[k] + at);
            left[k] = add_gradient(_mm256_and_si256(changes[k], run->active), left[k], above, corner[k]);
            corner[k] = above;
            seen = _mm256_max_epi16(seen, _mm256_abs_epi16(left[k]));
            store(rows[k] + at, left[k]);
        }
        taken += 2U * (size_t)LANES;
    }
    store(w->largest.of, _mm256_max_epi16(load(w->largest.of), seen));
}

/* Columns up to the next one where a lane ends, but no more than fit. */
TIT_AVX2 static pair_run next_run(const tit_pairs_work *w, const uint32_t widths[LANES], uint32_t from) {
    lane_words active;
    uint32_t end = from + RUN;
    uint32_t upper = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        active.of[i] = (widths[i] > from) ? UINT16_MAX : 0U;
        upper += (i >= TAKEN && widths[i] > from) ? 1U : 0U;
        end = (widths[i] > from && widths[i] < end) ? widths[i] : end;
    }
    end = (end > w->width) ? w->width : end;
    return (pair_run){.from = from, .count = end - from, .both = upper > 0U, .active = load(active.of)};
}

/* A lane that has come to its end goes on, but not from there. */
static void keep_places(const tit_pairs_work *w, size_t kept[LANES], const uint32_t widths[LANES], uint32_t x) {
    for (uint32_t i = 0; i < LANES; ++i) {
        kept[i] = (widths[i] == x) ? w->streams[i].place : kept[i];
    }
}

/* Begins a row: how wide it is in each lane. A lane whose stream is over is lost. */
static uint32_t begin_row(tit_pairs_work *w, uint32_t y, uint32_t widths[LANES]) {
    uint32_t widest = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        if (w->heights[i] > 0U && w->streams[i].place > w->ends[i]) {
            w->streams[i] = (pair_stream){.data = w->spare};
            w->largest.of[i] = (uint16_t)INT16_MAX;
            w->heights[i] = 0U;
        }
        widths[i] = (y < w->heights[i]) ? w->widths[i] : 0U;
        widest = (widths[i] > widest) ? widths[i] : widest;
    }
    return widest;
}

static void end_row(tit_pairs_work *w, const size_t kept[LANES]) {
    for (uint32_t i = 0; i < LANES; ++i) {
        w->streams[i].place = kept[i];
    }
}

/* What stands beside a row, for the next one: its last sample to the right, and its first one to the left. */
static void close_sides(int16_t *row, const uint32_t widths[LANES]) {
    for (uint32_t i = 0; i < LANES; ++i) {
        if (widths[i] > 0U) {
            row[(size_t)widths[i] * LANES + i] = row[(size_t)(widths[i] - 1U) * LANES + i];
        }
    }
    memcpy(row - LANES, row, LANES * sizeof *row);
}

/* A row among those at work. The first channel has KEPT_ROWS of them, and each of the others two that take turns. */
static int16_t *row_at(const tit_pairs_work *w, uint32_t index) {
    return w->rows + index * w->stride + SIDES * LANES;
}

/* The sample to the left of a row is the one above it. */
static void open_sides(int16_t *row, const int16_t *up) {
    memcpy(row - LANES, up, LANES * sizeof *row);
}

static void clear_rows(const tit_pairs_work *w) {
    memset(w->rows, 0, (size_t)KEPT_ROWS * w->stride * sizeof *w->rows);
}

TIT_AVX2 static titellus_status read_first(tit_pairs_work *w) {
    clear_rows(w);
    fill_levels(&w->slopes, tit_pair_slope_limits);
    fill_levels(&w->errors, tit_pair_error_limits);
    for (uint32_t y = 0; y < w->height; ++y) {
        int16_t *row = row_at(w, y % KEPT_ROWS);
        const int16_t *up = row_at(w, (y + KEPT_ROWS - 1U) % KEPT_ROWS);
        const int16_t *over = (y == 1U) ? up : row_at(w, (y + KEPT_ROWS - 2U) % KEPT_ROWS);
        int16_t *kept = w->kept + (size_t)y * w->width * LANES;
        uint32_t widths[LANES];
        size_t places[LANES] = {0};
        const uint32_t widest = begin_row(w, y, widths);
        open_sides(row, up);
        keep_places(w, places, widths, 0U);
        for (uint32_t x = 0; x < widest;) {
            const pair_run run = next_run(w, widths, x);
            const size_t at = (size_t)x * LANES;
            find_places(w->places, &w->slopes, up + at, over + at, run.count);
            take_first(w->streams, w->plan->first, w->places, w->taken, run.count, run.both);
            finish_first(w, row + at, up + at, kept + at, &run);
            x += run.count;
            keep_places(w, places, widths, x);
        }
        end_row(w, places);
        close_sides(row, widths);
    }
    return tit_guard_status(w->guard);
}

/* Takes apart what was kept of a run of the first channel. */
TIT_AVX2 static __attribute__((noinline)) void split_kept(const int16_t *kept, int16_t *row, uint32_t *places,
                                                          uint32_t count) {
    const __m256i levels = _mm256_set1_epi16((1 << LEVEL_BITS) - 1);
    for (uint32_t x = 0; x < count; ++x) {
        const __m256i v = load(kept);
        store(row, _mm256_srai_epi16(v, LEVEL_BITS));
        store_places(places, _mm256_slli_epi16(_mm256_and_si256(v, levels), TIT_PAIR_CODE_LOOK));
        kept += LANES;
        row += LANES;
        places += LANES;
    }
}

TIT_AVX2 static void read_others(tit_pairs_work *w, uint32_t y, int16_t *const rows[CHANNELS],
                                 const int16_t *const ups[2]) {
    const int16_t *kept = w->kept + (size_t)y * w->width * LANES;
    uint32_t widths[LANES];
    size_t places[LANES] = {0};
    const uint32_t widest = begin_row(w, y, widths);
    open_sides(rows[1], ups[0]);
    open_sides(rows[2], ups[1]);
    keep_places(w, places, widths, 0U);
    for (uint32_t x = 0; x < widest;) {
        const pair_run run = next_run(w, widths, x);
        const size_t at = (size_t)x * LANES;
        int16_t *const here[2] = {rows[1] + at, rows[2] + at};
        const int16_t *const above[2] = {ups[0] + at, ups[1] + at};
        split_kept(kept + at, rows[0] + at, w->places, run.count);
        take_pairs(w->streams, w->plan->pairs, w->places, w->taken, run.count, run.both);
        finish_others(w, here, above, &run);
        x += run.count;
        keep_places(w, places, widths, x);
    }
    end_row(w, places);
    close_sides(rows[1], widths);
    close_sides(rows[2], widths);
}

void tit_pairs_store(tit_lane_batch *b, const tit_lane_target *targets) {
    tit_pairs_work *w = b->pairs;
    uint32_t end = 0; /* of the rows that are asked for */
    for (uint32_t i = 0; i < b->count; ++i) {
        const uint32_t last = targets[i].part.top + targets[i].part.height;
        end = (b->done[i] && last > end) ? last : end;
    }
    const bool may_go_on = w->rows != NULL && tit_guard_spend(w->guard, (uint64_t)w->width * end * LANES * 2U);
    if (may_go_on) {
        clear_rows(w);
    }
    for (uint32_t y = 0; may_go_on && y < end; ++y) {
        int16_t *const rows[CHANNELS] = {row_at(w, 0U), row_at(w, 1U + y % 2U), row_at(w, 3U + y % 2U)};
        const int16_t *const ups[2] = {row_at(w, 2U - y % 2U), row_at(w, 4U - y % 2U)};
        read_others(w, y, rows, ups);
        tit_lanes_store_row(b, (const int16_t *const *)rows, CHANNELS, targets, y);
    }
    (void)begin_row(w, 0U, (uint32_t[LANES]){0});
    for (uint32_t i = 0; i < b->count; ++i) {
        b->done[i] = b->done[i] && may_go_on && w->largest.of[i] <= LARGEST;
    }
}

/* Points a lane to its stream, or to a copy that may be read beyond its end. Returns what is left of the spare room. */
static uint8_t *place_stream(tit_pairs_work *w, uint32_t lane, const tit_lane_stream *s, const uint8_t *file_end,
                             uint8_t *spare) {
    w->streams[lane] = (pair_stream){.data = s->data, .place = s->skip};
    w->ends[lane] = s->size * 8U;
    if ((size_t)(file_end - s->data) - s->size >= ROW_BYTES) {
        return spare;
    }
    memcpy(spare, s->data, s->size);
    memset(spare + s->size, 0, ROW_BYTES);
    w->streams[lane].data = spare;
    return spare + s->size + ROW_BYTES;
}

/* Finds room for a batch of streams. */
static bool open_work(tit_pairs_work *w, const tit_frame_context *c, const tit_lane_stream streams[LANES]) {
    size_t spare = ROW_BYTES;
    for (uint32_t i = 0; i < LANES; ++i) {
        const size_t behind =
            (w->heights[i] > 0U) ? (size_t)(c->data + c->size - streams[i].data) - streams[i].size : 0U;
        spare += (w->heights[i] > 0U && behind < ROW_BYTES) ? streams[i].size + ROW_BYTES : 0U;
    }
    w->stride = (size_t)(SIDES + w->width + BEHIND) * LANES;
    w->spare = tit_guard_alloc_briefly(c->guard, spare, 1U);
    w->kept = tit_guard_alloc_briefly(c->guard, (size_t)w->width * w->height * LANES, sizeof *w->kept);
    w->rows = tit_guard_alloc(c->guard, (2U + 3U) * w->stride, sizeof *w->rows);
    if (w->spare == NULL || w->kept == NULL || w->rows == NULL) {
        return false;
    }
    memset(w->spare, 0, ROW_BYTES);
    memset(w->rows, 0, (2U + 3U) * w->stride * sizeof *w->rows);
    uint8_t *next = w->spare + ROW_BYTES;
    for (uint32_t i = 0; i < LANES; ++i) {
        if (w->heights[i] > 0U) {
            next = place_stream(w, i, &streams[i], c->data + c->size, next);
        } else {
            w->streams[i] = (pair_stream){.data = w->spare};
        }
    }
    return true;
}

titellus_status tit_pairs_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_pairs_plan *plan,
                               tit_lane_batch *b) {
    tit_lane_stream streams[LANES] = {{0}};
    uint16_t *numbers = tit_guard_calloc(c->guard, 4U * (size_t)TIT_PAIR_MOST_LISTED, sizeof *numbers);
    tit_pairs_work *w = tit_guard_calloc(c->guard, 1U, sizeof *w);
    tit_other_pairs *others = tit_guard_alloc(c->guard, LANES, sizeof *others);
    b->pairs = w;
    b->lanes = LANES;
    if (numbers != NULL && w != NULL && others != NULL) {
        w->plan = plan;
        w->guard = c->guard;
        w->others = others;
        for (uint32_t i = 0; i < b->count; ++i) {
            b->done[i] = tit_pairs_open_group(c, frame, plan, b->groups[i], numbers, &b->colour_types[i], &others[i],
                                              &streams[i]);
            if (b->done[i]) {
                const tit_area a = tit_area_of_group(&frame->header, b->groups[i]);
                w->widths[i] = a.width;
                w->heights[i] = a.height;
                w->width = (a.width > w->width) ? a.width : w->width;
                w->height = (a.height > w->height) ? a.height : w->height;
            }
        }
        b->width = w->width;
        b->height = w->height;
        if (w->height > 0U && tit_guard_spend(c->guard, (uint64_t)w->width * w->height * LANES) &&
            open_work(w, c, streams)) {
            (void)read_first(w);
        }
    } else {
        tit_guard_free(c->guard, others);
    }
    tit_guard_free(c->guard, numbers);
    return tit_guard_status(c->guard);
}

void tit_pairs_close(tit_guard *guard, tit_pairs_work *w) {
    if (w != NULL) {
        tit_guard_free(guard, w->spare);
        tit_guard_free(guard, w->kept);
        tit_guard_free(guard, w->rows);
        tit_guard_free(guard, w->others);
        tit_guard_free(guard, w);
    }
}

#endif
