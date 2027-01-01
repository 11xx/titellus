#include "photo_quick.h"

#include <stdatomic.h>

#include "cpu.h"
#include "forward.h"
#include "memory.h"
#include "photo_fixed_plan.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    HEADER_BYTES = 32,
    PROBED_PIXELS = 1 << 15, /* enough to plan a picture of any size */
    PROBED_GROUPS = 32, /* at most, in which these pixels lie */
    SAMPLED_ROWS = 8, /* of a group, to choose its transform */
    RING = 2, /* rows of samples that are kept */
    NUMBER_BITS = 25, /* at most: a code of 15 bits, and 10 raw ones for the changes in a sheet, which have a sign */
};

/* What a thread needs for itself. */
typedef struct quick_worker {
    int16_t *samples; /* RING rows for each channel, of TIT_FIXED_STRIDE */
    tit_fixed_row row; /* of the channel at work */
    tit_fixed_counts counts[TIT_PHOTO_CHANNELS]; /* of the rows that this thread probed */
    uint8_t *room; /* for the stream of each channel */
    bool is_open;
} quick_worker;

typedef struct quick_job {
    const tit_pixels *pixels;
    tit_photo *photo;
    uint32_t group_dim;
    uint32_t columns;
    uint32_t count; /* of groups */
    uint32_t channels;
    uint32_t probes; /* groups that are probed, spread over the picture */
    uint32_t probe_rows; /* of each of them that is as high as the highest; lower ones have fewer */
    uint32_t highest;
    size_t channel_room; /* bytes of a group's channel, at most */
    bool plain;
    uint32_t threads;
    quick_worker *workers;
    tit_fixed_channel *plans;
    _Atomic bool failed; /* memory ran out */
} quick_job;

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static quick_worker *open_worker(quick_job *job, uint32_t worker) {
    quick_worker *w = &job->workers[worker];
    if (!w->is_open) {
        w->samples = tit_new_zeroed((size_t)RING * TIT_PHOTO_CHANNELS * TIT_FIXED_STRIDE, sizeof *w->samples);
        w->room = tit_new(job->channels * job->channel_room);
        w->is_open = w->samples != NULL && w->room != NULL;
        if (!w->is_open) {
            atomic_store(&job->failed, true);
            return NULL;
        }
    }
    return w;
}

static int16_t *sample_row(const quick_worker *w, uint32_t channel, uint32_t y) {
    return w->samples + (size_t)(channel * RING + y % RING) * TIT_FIXED_STRIDE + TIT_PHOTO_PADDING;
}

static void load_row(quick_worker *w, const tit_photo_group *g, uint32_t y, bool plain) {
    int16_t *const rows[TIT_PHOTO_CHANNELS] = {
        sample_row(w, 0U, y),
        sample_row(w, 1U, y),
        sample_row(w, 2U, y),
        sample_row(w, 3U, y),
    };
    tit_photo_load_row(g, y, rows, plain);
}

/* A group with the transform that suits it, which is the same each time. */
static tit_photo_group open_group(const quick_job *job, quick_worker *w, uint32_t index) {
    tit_photo_group g = tit_photo_group_at(job->pixels, job->channels, job->group_dim, index);
    int16_t *rows[RING][TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        rows[0][c] = sample_row(w, c, 0U);
        rows[1][c] = sample_row(w, c, 1U);
    }
    g.transform = tit_photo_choose_transform(&g, SAMPLED_ROWS, rows[0], rows[1], job->plain);
    return g;
}

/* Describes a row that was loaded after the one above it. */
static const tit_fixed_row *describe_row(quick_worker *w, const tit_photo_group *g, uint32_t channel, uint32_t y,
                                         bool plain) {
    tit_fixed_describe(&w->row, sample_row(w, channel, y), sample_row(w, channel, y + 1U), y == 0U, g->width, plain);
    return &w->row;
}

/* Counts numbers in some rows of a group. */
static void probe_group(void *context, uint32_t worker, uint32_t index) {
    quick_job *job = context;
    quick_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    const tit_photo_group g = open_group(job, w, tit_photo_sampled_group(index, job->probes, job->count));
    const uint32_t count = tit_photo_sampled_rows(job->probe_rows, g.height, job->highest);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t y = tit_photo_sampled_row(index, i, count, g.height);
        for (uint32_t row = (y < RING) ? 0U : y - (RING - 1U); row <= y; ++row) {
            load_row(w, &g, row, job->plain);
        }
        for (uint32_t c = 0; c < g.channels; ++c) {
            tit_fixed_count(w->counts[c], describe_row(w, &g, c, y, job->plain), g.width);
        }
    }
}

static bool make_plans(quick_job *job) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    if (scratch == NULL) {
        return false;
    }
    for (uint32_t c = 0; c < job->channels; ++c) {
        tit_fixed_counts sum = {{0}};
        for (uint32_t i = 0; i < job->threads; ++i) {
            for (uint32_t k = 0; k < TIT_FIXED_LEVELS * TIT_FIXED_SYMBOLS; ++k) {
                sum[k / TIT_FIXED_SYMBOLS][k % TIT_FIXED_SYMBOLS] +=
                    job->workers[i].counts[c][k / TIT_FIXED_SYMBOLS][k % TIT_FIXED_SYMBOLS];
            }
        }
        tit_fixed_make_codes(&job->plans[c], sum, scratch);
    }
    tit_drop(scratch);
    return true;
}

static void put_number(tit_forward *f, const tit_fixed_channel *plan, uint32_t level, int32_t error) {
    const tit_token t = tit_tokenize(tit_fixed_config, tit_pack_signed(error));
    const tit_prefix_code code = plan->prefix[level][t.token];
    tit_forward_put(f, code.bits | (uint64_t)t.extra << code.len, code.len + t.extra_bits);
}

/* The numbers of a channel in a group on their way out. */
typedef struct channel_stream {
    tit_forward out;
    const tit_fixed_channel *plan;
    uint32_t zeros; /* of a copy that has not ended */
    uint32_t level; /* where it began */
    bool ends_in_zero; /* the row before */
} channel_stream;

/* Begins a copy with a run of zeros at x, or goes on with one. */
static void take_run(channel_stream *s, tit_forward *f, const tit_fixed_row *row, uint32_t x) {
    if (s->zeros == 0U) {
        const bool follows_zero = (x > 0U) ? row->errors[x - 1U] == 0 : s->ends_in_zero;
        const uint32_t written = follows_zero ? 0U : 1U;
        if (!follows_zero) {
            put_number(f, s->plan, row->levels[x], row->errors[x]);
        }
        s->level = row->levels[x + written];
        s->zeros = TIT_FIXED_RUN - written;
    } else {
        s->zeros += TIT_FIXED_RUN;
    }
}

/* Writes the copy that has not ended, with some more zeros. */
static void end_copy(channel_stream *s, tit_forward *f, uint32_t more) {
    const uint32_t length = s->zeros + more;
    const uint32_t token = tit_fixed_copy_token(length);
    const tit_prefix_code code = s->plan->prefix[s->level][TIT_FIXED_NUMBER_TOKENS + token];
    const uint32_t raw = (token > 0U) ? token - 1U : 0U;
    const uint64_t extra = (length - TIT_FIXED_LEAST_COPY) & ((UINT32_C(1) << raw) - 1U);
    tit_forward_put(f, code.bits | extra << code.len, code.len + raw);
    s->zeros = 0;
}

/* Puts numbers of any size one by one, but for those of copies. */
static void put_slowly(channel_stream *s, tit_forward *f, const tit_fixed_row *row, uint32_t from, uint32_t to) {
    for (uint32_t x = from; x < to;) {
        if (x % TIT_FIXED_RUN == 0U && x + TIT_FIXED_RUN <= to) {
            uint32_t zeros = 0;
            while (zeros < TIT_FIXED_RUN && row->errors[x + zeros] == 0) {
                zeros += 1U;
            }
            if (zeros == TIT_FIXED_RUN) {
                take_run(s, f, row, x);
                x += TIT_FIXED_RUN;
                continue;
            }
        }
        if (s->zeros > 0U) {
            if (row->errors[x] == 0) {
                s->zeros += 1U;
                x += 1U;
                continue;
            }
            end_copy(s, f, 0U);
        }
        put_number(f, s->plan, row->levels[x], row->errors[x]);
        x += 1U;
    }
}

static void put_row(channel_stream *s, const tit_fixed_row *row, uint32_t width) {
    put_slowly(s, &s->out, row, 0U, width);
    s->ends_in_zero = row->errors[width - 1U] == 0;
}

#if TIT_VECTORS
enum {
    WORD = 56, /* bits that can be put at once */
    BLOCK = 4 * TIT_FIXED_RUN, /* numbers that are written together */
};

/* Codes and how many bits each has. */
typedef struct code_lanes {
    __m256i bits;
    __m256i counts;
} code_lanes;

TIT_AVX2 static inline __attribute__((always_inline)) __m256i load_table(const uint8_t *table) {
    return _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)table));
}

/* Chooses in every byte for which a bit of the levels is set, as _mm256_blendv_epi8 takes it. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i choice_by(__m256i levels, int bit) {
#if TIT_ARM
    const uint8x16_t one = vdupq_n_u8((uint8_t)(1U << bit));
    return (__m256i){vtstq_u8(levels.low, one), vtstq_u8(levels.high, one)};
#else
    return _mm256_slli_epi16(levels, 7 - bit);
#endif
}

/* Looks tokens up in the table of their level. Each bit of the levels chooses between halves of what is left. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i
look_up(const uint8_t tables[TIT_FIXED_LEVELS][TIT_FIXED_NUMBER_TOKENS], __m256i tokens, __m256i levels) {
    static_assert(TIT_FIXED_LEVELS == 6, "the last two tables have no other half");
    const __m256i bit0 = choice_by(levels, 0);
    const __m256i bit1 = choice_by(levels, 1);
    const __m256i bit2 = choice_by(levels, 2);
    __m256i v[TIT_FIXED_LEVELS];
    for (uint32_t k = 0; k < TIT_FIXED_LEVELS; ++k) {
        v[k] = _mm256_shuffle_epi8(load_table(tables[k]), tokens);
    }
    const __m256i v01 = _mm256_blendv_epi8(v[0], v[1], bit0);
    const __m256i v23 = _mm256_blendv_epi8(v[2], v[3], bit0);
    const __m256i v45 = _mm256_blendv_epi8(v[4], v[5], bit0);
    return _mm256_blendv_epi8(_mm256_blendv_epi8(v01, v23, bit1), v45, bit2);
}

/* Sixteen codes become eight, and those four. */
TIT_AVX2 static inline __attribute__((always_inline)) code_lanes join_codes(__m256i bits, __m256i counts) {
    const __m256i low = _mm256_set1_epi32(UINT16_MAX);
    const __m256i lower = _mm256_set1_epi64x(UINT32_MAX);
    const __m256i first = _mm256_and_si256(counts, low);
    const __m256i pairs =
        _mm256_or_si256(_mm256_and_si256(bits, low), _mm256_sllv_epi32(_mm256_srli_epi32(bits, 16), first));
    const __m256i pair_counts = _mm256_add_epi32(first, _mm256_srli_epi32(counts, 16));
    const __m256i second = _mm256_and_si256(pair_counts, lower);
    return (code_lanes){
        .bits =
            _mm256_or_si256(_mm256_and_si256(pairs, lower), _mm256_sllv_epi64(_mm256_srli_epi64(pairs, 32), second)),
        .counts = _mm256_add_epi64(second, _mm256_srli_epi64(pair_counts, 32)),
    };
}

/* Puts four codes in one word, if they fit, or in more. */
TIT_AVX2 static inline __attribute__((always_inline)) void put_four(tit_forward *f, code_lanes codes) {
    const __m256i upper = _mm256_sllv_epi64(_mm256_unpackhi_epi64(codes.bits, codes.bits), codes.counts);
    const __m256i bits = _mm256_or_si256(codes.bits, upper);
    const __m256i counts = _mm256_add_epi64(codes.counts, _mm256_unpackhi_epi64(codes.counts, codes.counts));
    const uint64_t count0 = (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(counts));
    const uint64_t count1 = (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(counts, 1));
    const uint64_t bits0 = (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(bits));
    const uint64_t bits1 = (uint64_t)_mm_cvtsi128_si64(_mm256_extracti128_si256(bits, 1));
    if (count0 + count1 <= WORD) {
        tit_forward_put(f, bits0 | bits1 << count0, count0 + count1);
    } else if (count0 <= WORD && count1 <= WORD) {
        tit_forward_put(f, bits0, count0);
        tit_forward_put(f, bits1, count1);
    } else {
        uint64_t each[4];
        uint64_t count[4];
        _mm256_storeu_si256((__m256i *)(void *)each, codes.bits);
        _mm256_storeu_si256((__m256i *)(void *)count, codes.counts);
        for (uint32_t i = 0; i < 4U; ++i) {
            tit_forward_put(f, each[i], count[i]);
        }
    }
}

/* The numbers of a block and what they are written as, sixteen in each lane but the numbers, whose order differs. */
typedef struct block_codes {
    code_lanes first;
    code_lanes second;
    uint32_t rare; /* a bit for each number whose code is not here, in the order of the numbers */
} block_codes;

TIT_AVX2 static inline __m256i load_signed(const int16_t *errors) {
    const __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)errors);
    return _mm256_xor_si256(_mm256_add_epi16(v, v), _mm256_srai_epi16(v, 15));
}

/* skipped has all bits set for numbers that are not to be written. */
TIT_AVX2 static inline __attribute__((always_inline)) block_codes find_codes(const tit_fixed_channel *plan,
                                                                             __m256i numbers, __m256i levels,
                                                                             __m256i skipped) {
    /* The token of a number below 1 << 8 is the larger one of what its halves say. */
    const __m128i of_low = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 8, 8, 8, 8, 8, 8, 8);
    const __m128i of_high = _mm_setr_epi8(0, 9, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12);
    const __m128i raw_bits = _mm_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 3, 4, 5, 6, 7, 0, 0, 0);
    const __m128i raw_masks = _mm_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 7, 15, 31, 63, 127, 0, 0, 0);
    const __m128i powers = _mm_setr_epi8(1, 2, 4, 8, 16, 32, 64, -128, 0, 0, 0, 0, 0, 0, 0, 0);
    const __m256i nibble = _mm256_set1_epi8(15);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i all = _mm256_set1_epi8(-1); /* also stands for larger numbers */
    const __m256i low = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(of_low), _mm256_and_si256(numbers, nibble));
    const __m256i high = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(of_high),
                                             _mm256_and_si256(_mm256_srli_epi16(numbers, 4), nibble));
    const __m256i tokens = _mm256_max_epu8(low, high);
    const __m256i lengths = _mm256_andnot_si256(skipped, look_up(plan->lengths, tokens, levels));
    const __m256i codes = _mm256_andnot_si256(skipped, look_up(plan->codes, tokens, levels));
    const __m256i raw = _mm256_and_si256(numbers, _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(raw_masks), tokens));
    const __m256i power = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(powers), lengths);
    const __m256i counts = _mm256_add_epi8(lengths, _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(raw_bits), tokens));
    /* Raw bits times the power that moves them behind the code, and the code. */
    const __m256i ones = _mm256_set1_epi8(1);
    const __m256i bits0 = _mm256_maddubs_epi16(_mm256_unpacklo_epi8(power, codes), _mm256_unpacklo_epi8(raw, ones));
    const __m256i bits1 = _mm256_maddubs_epi16(_mm256_unpackhi_epi8(power, codes), _mm256_unpackhi_epi8(raw, ones));
    return (block_codes){
        .first = join_codes(bits0, _mm256_unpacklo_epi8(counts, zero)),
        .second = join_codes(bits1, _mm256_unpackhi_epi8(counts, zero)),
        .rare = (uint32_t)_mm256_movemask_epi8(_mm256_or_si256(lengths, _mm256_cmpeq_epi8(numbers, all))),
    };
}

/* Which numbers of a block are part of copies, from a bit for each zero, all in the order of the row. */
static uint32_t find_copied(uint32_t zeros, uint32_t whole, bool goes_on) {
    const uint32_t runs = (whole >> 7U) * 0xFFU;
    /* Zeros right behind a whole run, up to the first other number: adding 1 changes these and that one. */
    const uint32_t behind = (runs << 8U | (goes_on ? 0xFFU : 0U)) & ~runs;
    const uint32_t some = zeros & behind;
    return runs | (some & ~(some + (behind & 0x01010101U)));
}

/* A bit for each byte whose bits are all set, the highest one. */
static inline uint32_t whole_bytes(uint32_t v) {
    return ((v & 0x7F7F7F7FU) + 0x01010101U) & v & 0x80808080U;
}

/* From the order in which bytes lie after packing to that of the row, or back. */
static inline uint32_t swap_middle(uint32_t v) {
    return (v & 0xFF0000FFU) | (v & 0xFF00U) << 8U | (v >> 8U & 0xFF00U);
}

/* Numbers in the order of the row that a mask in that order has bits for. */
TIT_AVX2 static __m256i spread_mask(uint32_t mask) {
    const __m256i each_bit = _mm256_set1_epi64x((int64_t)0x8040201008040201U);
    const __m256i places = _mm256_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 3,
                                            3, 3, 3, 3, 3, 3, 3);
    const __m256i bits = _mm256_shuffle_epi8(_mm256_set1_epi32((int32_t)mask), places);
    return _mm256_cmpeq_epi8(_mm256_and_si256(bits, each_bit), each_bit);
}

/* Puts a block run by run. rare and zeros have a bit for each such number, in the order of the row. */
TIT_AVX2 static void put_runs(channel_stream *s, tit_forward *f, const tit_fixed_row *row, uint32_t x,
                              const block_codes *codes, uint32_t rare, uint32_t zeros) {
    uint64_t code[BLOCK / 4];
    uint64_t count[BLOCK / 4];
    _mm256_storeu_si256((__m256i *)(void *)code, codes->first.bits);
    _mm256_storeu_si256((__m256i *)(void *)(code + 4), codes->second.bits);
    _mm256_storeu_si256((__m256i *)(void *)count, codes->first.counts);
    _mm256_storeu_si256((__m256i *)(void *)(count + 4), codes->second.counts);
    for (uint32_t i = 0; i < BLOCK / TIT_FIXED_RUN; ++i) {
        const uint32_t at = i * TIT_FIXED_RUN;
        if ((zeros >> at & UINT8_MAX) == UINT8_MAX) {
            take_run(s, f, row, x + at);
            continue;
        }
        uint32_t done = 0;
        if (s->zeros > 0U) {
            done = (uint32_t)__builtin_ctz(~(zeros >> at));
            end_copy(s, f, done);
        }
        if ((rare >> at & UINT8_MAX) == 0U) {
            tit_forward_put(f, code[2U * i], count[2U * i]);
            tit_forward_put(f, code[2U * i + 1U], count[2U * i + 1U]);
            continue;
        }
        for (; done < TIT_FIXED_RUN; ++done) {
            put_number(f, s->plan, row->levels[x + at + done], row->errors[x + at + done]);
        }
    }
}

TIT_AVX2 static void put_row_fast(channel_stream *s, const tit_fixed_row *row, uint32_t width) {
    tit_forward f = s->out;
    uint32_t x = 0;
    for (; x + BLOCK <= width; x += BLOCK) {
        const __m256i wide0 = load_signed(row->errors + x);
        const __m256i wide1 = load_signed(row->errors + x + BLOCK / 2);
        const __m256i numbers = _mm256_packus_epi16(wide0, wide1);
        const uint32_t zeros = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(numbers, _mm256_setzero_si256()));
        if (s->zeros > 0U && zeros == UINT32_MAX) {
            s->zeros += BLOCK;
            continue;
        }
        const __m256i levels =
            _mm256_packus_epi16(_mm256_loadu_si256((const __m256i *)(const void *)(row->levels + x)),
                                _mm256_loadu_si256((const __m256i *)(const void *)(row->levels + x + BLOCK / 2)));
        const bool has_copies = whole_bytes(zeros) != 0U || s->zeros > 0U;
        __m256i skipped = _mm256_setzero_si256();
        if (has_copies) {
            const uint32_t ordered = swap_middle(zeros);
            skipped = spread_mask(swap_middle(find_copied(ordered, whole_bytes(ordered), s->zeros > 0U)));
        }
        const block_codes codes = find_codes(s->plan, numbers, levels, skipped);
        if (has_copies || codes.rare != 0U) {
            put_runs(s, &f, row, x, &codes, swap_middle(codes.rare), swap_middle(zeros));
            continue;
        }
        put_four(&f, codes.first);
        put_four(&f, codes.second);
    }
    put_slowly(s, &f, row, x, width);
    s->ends_in_zero = row->errors[width - 1U] == 0;
    s->out = f;
}
#else
#define put_row_fast put_row
#endif

/* The start of a stream: the shared tree, the usual constants of the weighted guess and the colour transform. */
static void put_stream_header(tit_bits *out, tit_transform transform) {
    static const tit_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    tit_put(out, 3U, 2U);
    tit_put(out, 1U, 2U);
    tit_put(out, 0U, 7U); /* a colour transform of the channels from 0 on */
    tit_put_u32(out, &transform_field, (uint32_t)transform);
}

static void write_group(quick_job *job, quick_worker *w, uint32_t index) {
    const tit_photo_group g = open_group(job, w, index);
    channel_stream streams[TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < g.channels; ++c) {
        streams[c] = (channel_stream){.out.at = w->room + c * job->channel_room, .plan = &job->plans[c]};
    }
    for (uint32_t y = 0; y < g.height; ++y) {
        load_row(w, &g, y, job->plain);
        for (uint32_t c = 0; c < g.channels; ++c) {
            const tit_fixed_row *row = describe_row(w, &g, c, y, job->plain);
            if (job->plain) {
                put_row(&streams[c], row, g.width);
            } else {
                put_row_fast(&streams[c], row, g.width);
            }
        }
    }
    size_t bytes = HEADER_BYTES;
    for (uint32_t c = 0; c < g.channels; ++c) {
        if (streams[c].zeros > 0U) {
            end_copy(&streams[c], &streams[c].out, 0U);
        }
        bytes += (size_t)(streams[c].out.at - (w->room + c * job->channel_room)) + 1U;
    }
    tit_bits *out = &job->photo->group_bits[index];
    if (!tit_bits_reserve(out, bytes + TIT_BITS_SLACK)) {
        atomic_store(&job->failed, true);
        return;
    }
    put_stream_header(out, g.transform);
    for (uint32_t c = 0; c < g.channels; ++c) {
        tit_forward_append(out, w->room + c * job->channel_room, &streams[c].out);
    }
    tit_align(out);
}

/* The tree and the codes, and in a picture of several groups the header of an empty stream behind them. */
static bool put_shared(const quick_job *job, tit_bits *out) {
    if (!tit_bits_reserve(out, HEADER_BYTES)) {
        return false;
    }
    tit_put(out, 1U, 1U); /* default quantisation */
    tit_put(out, 1U, 1U); /* a shared tree */
    if (!tit_fixed_put_plan(out, job->plans, job->channels) || !tit_bits_reserve(out, HEADER_BYTES)) {
        return false;
    }
    if (job->count > 1U) {
        tit_put(out, 3U, 4U); /* the shared tree, usual constants, no transforms */
        tit_align(out);
    }
    return true;
}

/* The shared section comes first, beside the groups when it is one of its own. */
static void write_part(void *context, uint32_t worker, uint32_t index) {
    quick_job *job = context;
    quick_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    const bool has_shared = job->count > 1U;
    if (index == 0U && !put_shared(job, has_shared ? &job->photo->shared_bits : &job->photo->group_bits[0])) {
        atomic_store(&job->failed, true);
        return;
    }
    if (index > 0U || !has_shared) {
        write_group(job, w, index - (has_shared ? 1U : 0U));
    }
}

static bool open_job(quick_job *job, uint32_t threads) {
    tit_photo *photo = job->photo;
    job->workers = tit_new_zeroed(threads, sizeof *job->workers);
    job->plans = tit_new(job->channels * sizeof *job->plans);
    photo->groups = tit_new_zeroed(job->count, sizeof *photo->groups);
    photo->group_bits = tit_new_zeroed(job->count, sizeof *photo->group_bits);
    return job->workers != NULL && job->plans != NULL && photo->groups != NULL && photo->group_bits != NULL;
}

static void close_job(quick_job *job, uint32_t threads) {
    for (uint32_t i = 0; job->workers != NULL && i < threads; ++i) {
        tit_drop(job->workers[i].samples);
        tit_drop(job->workers[i].room);
    }
    tit_drop(job->workers);
    tit_drop(job->plans);
}

static bool run_job(quick_job *job, tit_pool *pool) {
    tit_photo *photo = job->photo;
    tit_pool_run(pool, job->probes, probe_group, job);
    if (atomic_load(&job->failed) || !make_plans(job)) {
        return false;
    }
    tit_pool_run(pool, (job->count > 1U) ? job->count + 1U : 1U, write_part, job);
    photo->shared = (tit_section){.data = photo->shared_bits.data, .size = photo->shared_bits.len};
    for (uint32_t i = 0; i < job->count; ++i) {
        photo->groups[i] = (tit_section){.data = photo->group_bits[i].data, .size = photo->group_bits[i].len};
    }
    return !atomic_load(&job->failed);
}

bool tit_photo_code_quickly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                            bool plain) {
    const uint32_t columns = (pixels->width + group_dim - 1U) / group_dim;
    const uint32_t rows = (pixels->height + group_dim - 1U) / group_dim;
    const uint32_t widest = (pixels->width < group_dim) ? pixels->width : group_dim;
    const uint32_t highest = (pixels->height < group_dim) ? pixels->height : group_dim;
    const uint32_t probes = (columns * rows < PROBED_GROUPS) ? columns * rows : PROBED_GROUPS;
    const uint32_t probe_rows = PROBED_PIXELS / (probes * widest);
    const uint32_t threads = tit_pool_threads(pool);
    tit_photo made = {.group_count = columns * rows};
    quick_job job = {
        .pixels = pixels,
        .photo = &made,
        .group_dim = group_dim,
        .columns = columns,
        .count = columns * rows,
        .channels = pixels->has_alpha ? 4U : 3U,
        .probes = probes,
        .probe_rows = (probe_rows == 0U) ? 1U : probe_rows,
        .highest = highest,
        .channel_room = ((size_t)widest * highest * NUMBER_BITS + 7U) / 8U + HEADER_BYTES,
        .plain = plain,
        .threads = threads,
    };
    const bool ok = open_job(&job, threads) && run_job(&job, pool);
    close_job(&job, threads);
    if (!ok) {
        tit_photo_release(&made);
        return false;
    }
    *photo = made;
    return true;
}
