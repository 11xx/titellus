#include "slope_stream.h"

#include "cpu.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

#define ALWAYS_INLINE inline __attribute__((always_inline))

enum {
    LANES = 8,
    GIVEN_BITS = 16, /* that a state gives up, or none */
    STATE_BITS = 32,
    SHORT_RAW_BITS = 12, /* twice this and 16, with 7 bits that wait, are less than a word */
};

bool tit_slope_codes_open(tit_slope_codes *slope_codes, const tit_codes *codes, uint32_t tokens) {
    tit_slope_codes *s = slope_codes;
    const size_t symbols = (size_t)codes->count * TIT_SLOPE_TOKENS;
    *s = (tit_slope_codes){
        .symbols = tit_new_zeroed(symbols, sizeof *s->symbols),
        .places = tit_new((size_t)codes->count * TIT_ANS_SCALE * sizeof *s->places),
        .are_short = tit_slope_raw_bits(tokens - 1U) <= SHORT_RAW_BITS,
    };
    if (s->symbols == NULL || s->places == NULL) {
        return false;
    }
    for (uint32_t k = 0; k < codes->count; ++k) {
        const tit_ans_code *from = &codes->codes[k];
        for (uint32_t t = 0; t < TIT_SLOPE_TOKENS; ++t) {
            s->symbols[k * TIT_SLOPE_TOKENS + t] = (tit_slope_symbol){
                .reciprocal = from->symbols[t].reciprocal,
                .freq = from->symbols[t].freq,
                .first = k * TIT_ANS_SCALE + from->symbols[t].first,
            };
        }
        memcpy(s->places + (size_t)k * TIT_ANS_SCALE, from->places, sizeof from->places);
    }
    return true;
}

void tit_slope_codes_close(tit_slope_codes *slope_codes) {
    tit_drop(slope_codes->symbols);
    tit_drop(slope_codes->places);
    *slope_codes = (tit_slope_codes){0};
}

tit_slope_end tit_slope_stream_start(uint8_t *end) {
    return (tit_slope_end){.at = end, .state = TIT_ANS_INITIAL};
}

/* Puts bits before all others, and moves whole bytes out. */
static ALWAYS_INLINE void put_bits(tit_slope_end *e, uint64_t bits, uint32_t count) {
    e->bits = e->bits << count | bits;
    e->count += count;
    const uint64_t word = e->bits << (63U - e->count) << 1U;
    memcpy(e->at - sizeof word, &word, sizeof word);
    e->at -= e->count >> 3U;
    e->count &= 7U;
}

/* What the state before each number gives up, below a bit that tells whether it does. */
typedef struct trace {
    uint32_t given[TIT_SLOPE_CHUNK];
} trace;

static ALWAYS_INLINE uint32_t trace_number(uint32_t state, const tit_slope_codes *codes, uint32_t number,
                                           uint32_t *given) {
    const tit_slope_symbol *s = &codes->symbols[number >> TIT_SLOPE_TOKEN_SHIFT];
    const uint32_t less = state >> GIVEN_BITS;
    const uint32_t gift = (state & UINT16_MAX) | 1U << GIVEN_BITS;
    const bool gives = state >> (STATE_BITS - TIT_ANS_LOG_SCALE) >= s->freq;
    *given = gives ? gift : 0U;
    state = gives ? less : state;
    const uint32_t turns = (uint32_t)(state * s->reciprocal >> (STATE_BITS + TIT_ANS_LOG_SCALE));
    return (turns << TIT_ANS_LOG_SCALE) + codes->places[(s->first + state) - turns * s->freq];
}

/* The states of all streams first, in turns, as each waits for memory that the others do not wait for. */
static ALWAYS_INLINE void trace_numbers(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                                        tit_slope_end *streams, uint32_t stream_count, trace *traces) {
    uint32_t states[TIT_SLOPE_STREAMS];
    for (uint32_t k = 0; k < stream_count; ++k) {
        states[k] = streams[k].state;
    }
    for (size_t i = count; i-- > 0U;) {
        for (uint32_t k = 0; k < stream_count; ++k) {
            states[k] = trace_number(states[k], codes, numbers[k][i], &traces[k].given[i]);
        }
    }
    for (uint32_t k = 0; k < stream_count; ++k) {
        streams[k].state = states[k];
    }
}

static ALWAYS_INLINE void trace_all(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                                    tit_slope_end *streams, uint32_t stream_count, trace *traces) {
    if (stream_count == TIT_SLOPE_STREAMS) {
        trace_numbers(codes, numbers, count, streams, TIT_SLOPE_STREAMS, traces);
        return;
    }
    for (uint32_t k = 0; k < stream_count; ++k) {
        trace_numbers(codes, numbers + k, count, streams + k, 1U, traces + k);
    }
}

/* Joins what the states gave up with the raw bits of the numbers from first up to but without end. */
static ALWAYS_INLINE void join_one_by_one(tit_slope_end *e, const uint32_t *numbers, const trace *t, size_t first,
                                          size_t end) {
    tit_slope_end at = *e;
    for (size_t i = end; i-- > first;) {
        const uint32_t given = t->given[i] >> GIVEN_BITS << 4U;
        const uint32_t raw = tit_slope_raw_bits(numbers[i] >> TIT_SLOPE_TOKEN_SHIFT & (TIT_SLOPE_TOKENS - 1U));
        const uint64_t extra = numbers[i] & ((1U << TIT_SLOPE_TOKEN_SHIFT) - 1U);
        put_bits(&at, extra << given | (t->given[i] & UINT16_MAX), raw + given);
    }
    *e = at;
}

static void put_plainly(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                        tit_slope_end *streams, uint32_t stream_count) {
    trace traces[TIT_SLOPE_STREAMS];
    trace_all(codes, numbers, count, streams, stream_count, traces);
    for (uint32_t k = 0; k < stream_count; ++k) {
        join_one_by_one(&streams[k], numbers[k], &traces[k], 0U, count);
    }
}

#if TIT_VECTORS
/* The same for whole vectors, from the start up to end. */
TIT_AVX2 static ALWAYS_INLINE void join_vectors(tit_slope_end *e, const uint32_t *numbers, const trace *t, size_t end,
                                                bool are_short) {
    static_assert(TIT_SLOPE_TOKENS == 128, "a token fills the bits between");
    const __m256i low_half = _mm256_set1_epi64x(UINT32_MAX);
    const __m256i low_bits = _mm256_set1_epi32(UINT16_MAX);
    const __m256i extra_mask = _mm256_set1_epi32((1 << TIT_SLOPE_TOKEN_SHIFT) - 1);
    const __m256i token_mask = _mm256_set1_epi32(TIT_SLOPE_TOKENS - 1);
    const __m256i split = _mm256_set1_epi32(1 << tit_slope_config.split);
    const __m256i before = _mm256_set1_epi32((1 << tit_slope_config.split) - (2 << tit_slope_config.msb));
    tit_slope_end at = *e;
    for (size_t i = end; i > 0U; i -= LANES) {
        const __m256i states = _mm256_loadu_si256((const __m256i *)(const void *)(t->given + i - LANES));
        const __m256i number = _mm256_loadu_si256((const __m256i *)(const void *)(numbers + i - LANES));
        const __m256i token = _mm256_and_si256(_mm256_srli_epi32(number, TIT_SLOPE_TOKEN_SHIFT), token_mask);
        const __m256i steps = _mm256_srli_epi32(_mm256_sub_epi32(token, before), 2);
        const __m256i raw = _mm256_andnot_si256(_mm256_cmpgt_epi32(split, token), steps);
        const __m256i given = _mm256_slli_epi32(_mm256_srli_epi32(states, GIVEN_BITS), 4);
        const __m256i counts = _mm256_add_epi32(raw, given);
        const __m256i values = _mm256_or_si256(_mm256_sllv_epi32(_mm256_and_si256(number, extra_mask), given),
                                               _mm256_and_si256(states, low_bits));
        if (are_short) {
            const __m256i first_counts = _mm256_and_si256(counts, low_half);
            const __m256i pairs = _mm256_or_si256(_mm256_and_si256(values, low_half),
                                                  _mm256_sllv_epi64(_mm256_srli_epi64(values, 32), first_counts));
            const __m256i pair_counts = _mm256_add_epi64(first_counts, _mm256_srli_epi64(counts, 32));
            uint64_t pair[LANES / 2];
            uint64_t pair_count[LANES / 2];
            _mm256_storeu_si256((__m256i *)(void *)pair, pairs);
            _mm256_storeu_si256((__m256i *)(void *)pair_count, pair_counts);
            for (uint32_t k = LANES / 2; k-- > 0U;) {
                put_bits(&at, pair[k], (uint32_t)pair_count[k]);
            }
        } else {
            uint32_t value[LANES];
            uint32_t value_count[LANES];
            _mm256_storeu_si256((__m256i *)(void *)value, values);
            _mm256_storeu_si256((__m256i *)(void *)value_count, counts);
            for (uint32_t k = LANES; k-- > 0U;) {
                put_bits(&at, value[k], value_count[k]);
            }
        }
    }
    *e = at;
}

TIT_AVX2 static void put_fast(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                              tit_slope_end *streams, uint32_t stream_count) {
    trace traces[TIT_SLOPE_STREAMS];
    const uint32_t whole = count / LANES * LANES;
    trace_all(codes, numbers, count, streams, stream_count, traces);
    for (uint32_t k = 0; k < stream_count; ++k) {
        join_one_by_one(&streams[k], numbers[k], &traces[k], whole, count);
        if (codes->are_short) {
            join_vectors(&streams[k], numbers[k], &traces[k], whole, true);
        } else {
            join_vectors(&streams[k], numbers[k], &traces[k], whole, false);
        }
    }
}
#endif

void tit_slope_stream_put(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                          tit_slope_end *streams, uint32_t stream_count) {
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        put_fast(codes, numbers, count, streams, stream_count);
        return;
    }
#endif
    put_plainly(codes, numbers, count, streams, stream_count);
}

bool tit_slope_stream_append(tit_bits *out, tit_slope_end *stream, const uint8_t *end) {
    put_bits(stream, stream->state, STATE_BITS);
    const size_t bytes = (size_t)(end - stream->at);
    if (!tit_bits_reserve(out, bytes + 2U * sizeof out->bits)) {
        return false;
    }
    tit_put(out, stream->bits & ((1U << stream->count) - 1U), stream->count);
    size_t i = 0;
    for (; i + sizeof(uint64_t) <= bytes; i += sizeof(uint64_t)) { /* moved by the bits of out's last byte */
        uint64_t word;
        memcpy(&word, stream->at + i, sizeof word);
        const uint64_t moved = out->bits | word << out->count;
        memcpy(out->data + out->len, &moved, sizeof moved);
        out->len += sizeof moved;
        out->bits = word >> (63U - out->count) >> 1U;
    }
    for (; i < bytes; ++i) {
        tit_put(out, stream->at[i], 8U);
    }
    tit_align(out);
    return true;
}
