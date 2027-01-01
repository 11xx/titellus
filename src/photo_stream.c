#include "photo_stream.h"

#include <stdatomic.h>

#include "cpu.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    ROOM_PER_NUMBER = 3, /* 12 bits for the least likely symbol, and up to 10 raw ones */
    ROOM_SLACK = 32,
};

static void prepare_code(const tit_ans_code *from, tit_uint_config config, uint32_t code, tit_stream_codes *to) {
    tit_stream_symbol *symbols = &to->symbols[code << TIT_PHOTO_LOG_TOKENS];
    for (uint32_t t = 0; t < 1U << TIT_PHOTO_LOG_TOKENS; ++t) {
        const tit_ans_symbol *s = &from->symbols[t];
        symbols[t] = (tit_stream_symbol){
            .reciprocal = s->reciprocal,
            .limit = ((uint32_t)s->freq << (32 - TIT_ANS_LOG_SCALE)) - 1U, /* no state is above it for the full scale */
            .freq = s->freq,
            .first = code * TIT_ANS_SCALE + s->first,
        };
    }
    memcpy(to->places + (size_t)code * TIT_ANS_SCALE, from->places, sizeof from->places);
    uint16_t *symbol_of = to->symbol_of + ((size_t)code << TIT_PHOTO_NUMBER_BITS);
    for (uint32_t n = 0; n < TIT_PHOTO_NUMBERS;) {
        const tit_token t = tit_tokenize(config, n); /* the first number of the token */
        symbols[t.token].raw_bits = t.extra_bits;
        for (const uint32_t next = n + (1U << t.extra_bits); n < next; ++n) {
            symbol_of[n] = (uint16_t)(code << TIT_PHOTO_LOG_TOKENS | t.token);
        }
    }
}

/* Describes the codes one by one, each in an output of its own, and prepares them. */
typedef struct code_work {
    const tit_photo_plan *plan;
    tit_stream_codes *codes;
    tit_bits outputs[TIT_PHOTO_MAX_CODES];
    _Atomic bool failed;
} code_work;

static void put_code(void *context, uint32_t worker, uint32_t index) {
    code_work *w = context;
    (void)worker;
    uint32_t counts[1 << TIT_PHOTO_LOG_TOKENS] = {0};
    memcpy(counts, w->plan->counts[index], sizeof w->plan->counts[index]);
    tit_ans_code *ans = tit_new(sizeof *ans);
    if (ans != NULL && tit_put_ans_code(&w->outputs[index], counts, TIT_PHOTO_LOG_TOKENS, ans)) {
        prepare_code(ans, tit_photo_configs[w->plan->configs[index]], index, w->codes);
    } else {
        atomic_store(&w->failed, true);
    }
    tit_drop(ans);
}

bool tit_stream_put_codes(tit_bits *out, tit_pool *pool, const tit_photo_plan *plan, tit_stream_codes *codes) {
    if (!tit_bits_reserve(out, 8U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not prefix codes */
    tit_put(out, TIT_PHOTO_LOG_TOKENS - 5U, 2U);
    code_work w = {.plan = plan, .codes = codes};
    tit_pool_run(pool, plan->codes, put_code, &w);
    bool ok = !atomic_load(&w.failed);
    for (uint32_t i = 0; i < plan->codes; ++i) {
        ok = ok && tit_put_uint_config(out, tit_photo_configs[plan->configs[i]], TIT_PHOTO_LOG_TOKENS);
    }
    for (uint32_t i = 0; i < plan->codes; ++i) {
        ok = ok && tit_put_bits(out, &w.outputs[i]);
        tit_drop(w.outputs[i].data);
    }
    return ok;
}

size_t tit_stream_room(size_t count) {
    return count * ROOM_PER_NUMBER + ROOM_SLACK;
}

static inline __attribute__((always_inline)) void put_number(tit_backward *b, const tit_stream_codes *codes,
                                                             tit_packed packed) {
    const tit_stream_symbol *s = &codes->symbols[codes->symbol_of[packed]];
    const uint32_t raw = s->raw_bits;
    const uint64_t extra = packed & ((UINT64_C(1) << raw) - 1U);
    const uint32_t given = (b->state > s->limit) ? 16U : 0U;
    b->bits = (b->bits << raw | extra) << given | (b->state & ((UINT64_C(1) << given) - 1U));
    b->count += raw + given;
    const uint32_t less = b->state >> 16U;
    const uint32_t state = (b->state > s->limit) ? less : b->state;
    const uint32_t turns = (uint32_t)(state * s->reciprocal >> (32 + TIT_ANS_LOG_SCALE));
    b->state = (turns << TIT_ANS_LOG_SCALE) + codes->places[(s->first + state) - turns * s->freq];
}

/* Moves whole bytes out. Two numbers may be put before each of these. */
static inline __attribute__((always_inline)) void flush(tit_backward *b) {
    const uint64_t word = b->bits << (63U - b->count) << 1U;
    memcpy(b->at - sizeof word, &word, sizeof word);
    b->at -= b->count >> 3U;
    b->count &= 7U;
}

void tit_backward_put(tit_backward *b, const tit_stream_codes *codes, const tit_packed *numbers, size_t count) {
    tit_backward at = *b;
    if ((count & 1U) != 0U) {
        put_number(&at, codes, numbers[--count]);
        flush(&at);
    }
    for (; count > 0U; count -= 2U) {
        put_number(&at, codes, numbers[count - 1U]);
        put_number(&at, codes, numbers[count - 2U]);
        flush(&at);
    }
    *b = at;
}

bool tit_backward_append(tit_bits *out, tit_backward *b, const uint8_t *end) {
    b->bits = b->bits << 32U | b->state;
    b->count += 32U;
    flush(b);
    const size_t bytes = (size_t)(end - b->at);
    if (!tit_bits_reserve(out, bytes + 16U)) {
        return false;
    }
    tit_put(out, b->bits & ((1U << b->count) - 1U), b->count);
    tit_put_bytes(out, b->at, bytes);
    tit_align(out);
    return true;
}

static void put_streams(const tit_stream_codes *codes, const tit_stream streams[TIT_STREAMS],
                        tit_backward ends[TIT_STREAMS]) {
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        tit_backward_put(&ends[i], codes, streams[i].numbers, streams[i].count);
    }
}

#if TIT_VECTORS
/*
 * The same in two steps for a few thousand numbers at a time. Only the states have to wait for each other, so what
 * they give up is written down first, and joined with the raw bits in vectors afterwards.
 */
enum {
    CHUNK = 2048,
    LANES = 8,
};

/* For each number the state before it, and how many bits it puts: raw ones, and 16 if the state gives up some. */
typedef struct tit_trace {
    uint32_t states[CHUNK];
    uint8_t counts[CHUNK];
} tit_trace;

TIT_AVX2 static inline const tit_stream_symbol *symbol_of(const tit_stream_codes *codes, tit_packed packed) {
    return &codes->symbols[codes->symbol_of[packed]];
}

/* The state after a symbol, for one that has given up its bits already. */
TIT_AVX2 static inline uint32_t next_state(uint32_t state, const tit_stream_codes *codes, const tit_stream_symbol *s) {
    const uint32_t turns = (uint32_t)(state * s->reciprocal >> (32 + TIT_ANS_LOG_SCALE));
    return (turns << TIT_ANS_LOG_SCALE) + codes->places[(s->first + state) - turns * s->freq];
}

TIT_AVX2 static inline uint32_t trace_number(uint32_t state, const tit_stream_codes *codes, tit_packed packed,
                                             tit_trace *trace, size_t i) {
    const tit_stream_symbol *s = symbol_of(codes, packed);
    const uint32_t less = state >> 16U;
    const bool gives = state > s->limit;
    trace->states[i] = state;
    trace->counts[i] = (uint8_t)(s->raw_bits + (gives ? 16U : 0U));
    return next_state(gives ? less : state, codes, s);
}

/* Appends the bits of eight numbers at a time, two of which fit a word. first and count are multiples of eight. */
TIT_AVX2 static void join_bits(tit_backward *b, const tit_packed *numbers, const tit_trace *trace, size_t first,
                               size_t count) {
    const __m256i one = _mm256_set1_epi32(1);
    const __m256i low_half = _mm256_set1_epi64x(UINT32_MAX);
    const __m256i sixteen = _mm256_set1_epi32(16);
    uint8_t *at = b->at;
    uint64_t bits = b->bits;
    uint64_t held = b->count;
    for (size_t i = count; i > first; i -= LANES) {
        const __m256i counts = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(trace->counts + i - LANES)));
        const __m256i states = _mm256_loadu_si256((const __m256i *)(trace->states + i - LANES));
        const __m256i number = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(numbers + i - LANES)));
        const __m256i given = _mm256_and_si256(counts, sixteen);
        /* The packed number below its raw bits' end, moved over what the state gives up. */
        const __m256i masks = _mm256_sub_epi32(_mm256_sllv_epi32(one, counts), one);
        const __m256i given_masks = _mm256_sub_epi32(_mm256_sllv_epi32(one, given), one);
        const __m256i values = _mm256_or_si256(_mm256_and_si256(_mm256_sllv_epi32(number, given), masks),
                                               _mm256_and_si256(states, given_masks));
        const __m256i first_counts = _mm256_and_si256(counts, low_half);
        const __m256i pairs = _mm256_or_si256(_mm256_and_si256(values, low_half),
                                              _mm256_sllv_epi64(_mm256_srli_epi64(values, 32), first_counts));
        const __m256i pair_counts = _mm256_add_epi64(first_counts, _mm256_srli_epi64(counts, 32));
        uint64_t pair[LANES / 2];
        uint64_t pair_count[LANES / 2];
        _mm256_storeu_si256((__m256i *)(void *)pair, pairs);
        _mm256_storeu_si256((__m256i *)(void *)pair_count, pair_counts);
        for (uint32_t k = LANES / 2; k-- > 0U;) {
            bits = bits << pair_count[k] | pair[k];
            held += pair_count[k];
            const uint64_t word = bits << (63U - held) << 1U;
            memcpy(at - sizeof word, &word, sizeof word);
            at -= held >> 3U;
            held &= 7U;
        }
    }
    *b = (tit_backward){.at = at, .bits = bits, .count = (uint32_t)held, .state = b->state};
}

/* Puts the numbers before these places of some streams, which take turns, so that none waits for its state. */
TIT_AVX2 static inline __attribute__((always_inline)) void put_chunk(const tit_stream_codes *codes,
                                                                     const tit_packed *const *from, tit_backward *ends,
                                                                     uint32_t streams, size_t count) {
    tit_trace traces[TIT_STREAMS];
    uint32_t states[TIT_STREAMS];
    for (uint32_t k = 0; k < streams; ++k) {
        states[k] = ends[k].state;
    }
    for (size_t i = count; i-- > 0U;) {
        for (uint32_t k = 0; k < streams; ++k) {
            states[k] = trace_number(states[k], codes, from[k][i], &traces[k], i);
        }
    }
    for (uint32_t k = 0; k < streams; ++k) {
        ends[k].state = states[k];
        join_bits(&ends[k], from[k], &traces[k], 0U, count);
    }
}

/* Puts as much of neighbouring streams as the shortest has left. The number of streams is known where this is used. */
TIT_AVX2 static inline __attribute__((always_inline)) void put_together(const tit_stream_codes *codes,
                                                                        const tit_stream *streams, size_t *left,
                                                                        tit_backward *ends, uint32_t count) {
    size_t common = left[0];
    for (uint32_t i = 1; i < count; ++i) {
        common = (left[i] < common) ? left[i] : common;
    }
    while (common > 0U) {
        const size_t chunk = (common < CHUNK) ? common : CHUNK;
        const tit_packed *from[TIT_STREAMS];
        for (uint32_t i = 0; i < count; ++i) {
            left[i] -= chunk;
            from[i] = streams[i].numbers + left[i];
        }
        put_chunk(codes, from, ends, count, chunk);
        common -= chunk;
    }
}

/* Puts a stream with long runs of a symbol that has no raw bits and is so likely that its states rarely give up any. */
TIT_AVX2 static void put_sparse(const tit_stream_codes *codes, const tit_packed *numbers, size_t count,
                                tit_backward *end) {
    tit_trace trace; /* filled from its end */
    tit_packed traced[CHUNK];
    size_t first = CHUNK;
    for (size_t i = count; i > 0U; i -= LANES) {
        const tit_packed *from = numbers + i - LANES;
        const __m128i block = _mm_loadu_si128((const __m128i *)from);
        const __m128i same = _mm_cmpeq_epi16(block, _mm_set1_epi16((int16_t)from[0]));
        const tit_stream_symbol *s = symbol_of(codes, from[0]);
        if (_mm_movemask_epi8(same) == 0xFFFF && s->raw_bits == 0U) {
            uint32_t state = end->state;
            for (uint32_t k = 0; k < LANES && s->freq < TIT_ANS_SCALE; ++k) {
                if (state > s->limit) {
                    join_bits(end, traced, &trace, first, CHUNK);
                    first = CHUNK;
                    end->bits = end->bits << 16U | (state & 0xFFFFU);
                    end->count += 16U;
                    flush(end);
                    state >>= 16U;
                }
                state = next_state(state, codes, s);
            }
            end->state = state;
            continue;
        }
        if (first == 0U) {
            join_bits(end, traced, &trace, first, CHUNK);
            first = CHUNK;
        }
        first -= LANES;
        _mm_storeu_si128((__m128i *)(traced + first), block);
        uint32_t state = end->state;
        for (size_t k = LANES; k-- > 0U;) {
            state = trace_number(state, codes, from[k], &trace, first + k);
        }
        end->state = state;
    }
    join_bits(end, traced, &trace, first, CHUNK);
}

TIT_AVX2 static void put_streams_fast(const tit_stream_codes *codes, const tit_stream streams[TIT_STREAMS],
                                      tit_backward ends[TIT_STREAMS]) {
    static_assert(TIT_STREAMS == 4, "all are put together, then pairs, then each");
    size_t left[TIT_STREAMS];
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        const size_t odd = streams[i].count % LANES;
        left[i] = streams[i].count - odd;
        tit_backward_put(&ends[i], codes, streams[i].numbers + left[i], odd);
    }
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        if (streams[i].is_sparse) {
            put_sparse(codes, streams[i].numbers, left[i], &ends[i]);
            left[i] = 0;
        }
    }
    put_together(codes, streams, left, ends, 4U);
    put_together(codes, streams, left, ends, 2U);
    put_together(codes, streams + 2, left + 2, ends + 2, 2U);
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        put_together(codes, streams + i, left + i, ends + i, 1U);
    }
}
#endif

void tit_stream_write(const tit_stream_codes *codes, tit_stream streams[TIT_STREAMS], bool plain) {
    tit_backward ends[TIT_STREAMS];
    const uint8_t *stops[TIT_STREAMS];
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        stops[i] = streams[i].room + tit_stream_room(streams[i].count);
        ends[i] = (tit_backward){.at = streams[i].room + tit_stream_room(streams[i].count), .state = TIT_ANS_INITIAL};
    }
#if TIT_VECTORS
    if (!plain) {
        put_streams_fast(codes, streams, ends);
    } else {
        put_streams(codes, streams, ends);
    }
#else
    (void)plain;
    put_streams(codes, streams, ends);
#endif
    for (uint32_t i = 0; i < TIT_STREAMS; ++i) {
        streams[i].failed = streams[i].count > 0U && !tit_backward_append(streams[i].out, &ends[i], stops[i]);
    }
}
