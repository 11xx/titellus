#include "symbols.h"

#include <float.h>
#include <stdatomic.h>

#include "cpu.h"
#include "logarithm.h"
#include "memory.h"
#include "symbols_lanes.h"

enum {
    LEAST_LOG_ALPHABET = 5, /* that can be written */
    LENGTH_LOG_ALPHABET = 8, /* as the standard fixes it for the configuration of lengths */
    LEAST_FIRST_LENGTH = 8, /* that can be written */
    TURNS = 128, /* symbols of a stream whose states are found before their bits are put */
    CODE_BITS = 10, /* about what a code takes besides its frequencies */
    LANES = 8,
    FEW = 64, /* numbers in a context that is never worth a code of its own */
    UNSEEN_BITS = 14, /* of a token that a code does not have yet */
    TABLE_BITS = 4, /* and each symbol, besides half its frequency's logarithm */
    LEAST_LANES = 5, /* in use, from which on vectors are quicker */
    AT_A_TIME = 1 << 12, /* symbols of a stream between two looks at the room for it */
    USUAL = 8, /* so many symbols mostly take less than the longest one of them may */
};

bool tit_symbols_reserve(tit_symbols *s, size_t more) {
    tit_symbol *grown = tit_grow(s->items, &s->capacity, s->count + more, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    s->items = grown;
    return true;
}

void tit_add_counts(tit_counts *sum, const tit_counts *more, uint32_t contexts) {
    for (uint32_t c = 0; c < contexts; ++c) {
        for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
            sum->of[c][t] += more->of[c][t];
        }
    }
}

/* What a cost is made of, summed up in lanes so that vector code adds in the same order and comes to the same bits. */
typedef struct cost_sums {
    uint32_t total[LANES];
    uint32_t used[LANES];
    float logs[LANES];
    float products[LANES];
} cost_sums;

/* Sums up the counts of two sets taken together. */
static inline __attribute__((always_inline)) void sum_costs(cost_sums *s, const uint32_t *restrict a,
                                                            const uint32_t *restrict b, uint32_t tokens) {
    uint32_t total[LANES] = {0};
    uint32_t used[LANES] = {0};
    float logs[LANES] = {0};
    float products[LANES] = {0};
    for (uint32_t t = 0; t < tokens; t += LANES) {
        for (uint32_t i = 0; i < LANES; ++i) {
            const uint32_t count = a[t + i] + b[t + i];
            const float l = tit_log2(count | (uint32_t)(count == 0U));
            total[i] += count;
            used[i] += (uint32_t)(count != 0U);
            logs[i] += l;
            products[i] += (float)count * l;
        }
    }
    memcpy(s->total, total, sizeof total);
    memcpy(s->used, used, sizeof used);
    memcpy(s->logs, logs, sizeof logs);
    memcpy(s->products, products, sizeof products);
}

#if TIT_X86
TIT_AVX2 static void sum_costs_avx2(cost_sums *s, const uint32_t *a, const uint32_t *b, uint32_t tokens) {
    sum_costs(s, a, b, tokens);
}
#endif

/* The cost of two sets of counts taken together; tokens is a multiple of LANES. */
static float cost_together(const uint32_t *a, const uint32_t *b, uint32_t tokens) {
    cost_sums s;
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        sum_costs_avx2(&s, a, b, tokens);
    } else {
        sum_costs(&s, a, b, tokens);
    }
#else
    sum_costs(&s, a, b, tokens);
#endif
    uint32_t total = 0;
    uint32_t used = 0;
    float logs = 0.0F;
    float products = 0.0F;
    for (uint32_t i = 0; i < LANES; ++i) {
        total += s.total[i];
        used += s.used[i];
        logs += s.logs[i];
        products += s.products[i];
    }
    if (used <= 1U) {
        return (float)(used * CODE_BITS);
    }
    const float log_total = tit_log2(total);
    float table = logs + (float)used * ((float)(TIT_ANS_LOG_SCALE + TABLE_BITS) - log_total);
    table = (table < (float)(used * TABLE_BITS)) ? (float)(used * TABLE_BITS) : table;
    return (float)total * log_total - products + table + (float)CODE_BITS;
}

float tit_counts_cost(const uint32_t *counts, uint32_t tokens) {
    static const uint32_t none[TIT_TOKENS] = {0};
    return cost_together(counts, none, (tokens + LANES - 1U) / LANES * LANES);
}

/* The counts of some contexts without the tokens that never occur, and room for the sums of as many codes. */
typedef struct dense_counts {
    uint32_t *own;
    uint32_t *sums;
    uint32_t tokens; /* in a row; a multiple of LANES */
    uint32_t totals[TIT_MOST_SHARING];
} dense_counts;

static bool gather_counts(dense_counts *d, const uint32_t (*counts)[TIT_TOKENS], uint32_t contexts) {
    uint32_t any[TIT_TOKENS] = {0};
    for (uint32_t c = 0; c < contexts; ++c) {
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
            any[t] |= counts[c][t];
            total += counts[c][t];
        }
        d->totals[c] = total;
    }
    uint8_t list[TIT_TOKENS];
    uint32_t used = 0;
    for (uint32_t t = 0; t < TIT_TOKENS; ++t) {
        if (any[t] != 0U) {
            list[used++] = (uint8_t)t;
        }
    }
    d->tokens = (used + LANES - 1U) / LANES * LANES;
    d->own = tit_new_zeroed(2U * (size_t)contexts * d->tokens + 1U, sizeof *d->own);
    if (d->own == NULL) {
        return false;
    }
    d->sums = d->own + (size_t)contexts * d->tokens;
    for (uint32_t c = 0; c < contexts; ++c) {
        for (uint32_t i = 0; d->totals[c] != 0U && i < used; ++i) {
            d->own[(size_t)c * d->tokens + i] = counts[c][list[i]];
        }
    }
    return true;
}

/* What each token takes in each code as it is now. */
static float *price_tokens(const dense_counts *d, uint32_t codes) {
    float *bits = tit_new((size_t)codes * d->tokens * sizeof *bits);
    for (uint32_t k = 0; bits != NULL && k < codes; ++k) {
        const uint32_t *sums = d->sums + (size_t)k * d->tokens;
        uint32_t total = 0;
        for (uint32_t t = 0; t < d->tokens; ++t) {
            total += sums[t];
        }
        const float log_total = tit_log2(total);
        for (uint32_t t = 0; t < d->tokens; ++t) {
            bits[(size_t)k * d->tokens + t] = (sums[t] > 0U) ? log_total - tit_log2(sums[t]) : (float)UNSEEN_BITS;
        }
    }
    return bits;
}

/* The code that takes the fewest bits for a context whose few numbers hardly change it. */
static uint8_t cheapest_code(const float *token_bits, const uint32_t *own, uint32_t tokens, uint32_t codes) {
    float costs[TIT_MAX_CONTEXTS] = {0};
    for (uint32_t t = 0; t < tokens; ++t) {
        for (uint32_t k = 0; own[t] != 0U && k < codes; ++k) {
            costs[k] += (float)own[t] * token_bits[(size_t)k * tokens + t];
        }
    }
    uint32_t best = 0;
    for (uint32_t k = 1; k < codes; ++k) {
        best = (costs[k] < costs[best]) ? k : best;
    }
    return (uint8_t)best;
}

bool tit_share_codes(const uint32_t (*counts)[TIT_TOKENS], uint32_t contexts, uint32_t most, uint8_t *map,
                     uint32_t *codes) {
    static const uint32_t none[TIT_TOKENS] = {0};
    dense_counts d;
    if (!gather_counts(&d, counts, contexts)) {
        return false;
    }
    float costs[TIT_MAX_CONTEXTS];
    float *token_bits = NULL;
    memset(map, 0, contexts * sizeof *map);
    *codes = 0;
    for (uint32_t round = 0; round < contexts; ++round) {
        uint32_t next = 0; /* the context with the most numbers that has no code yet */
        for (uint32_t c = 1; c < contexts; ++c) {
            next = (d.totals[c] > d.totals[next]) ? c : next;
        }
        if (d.totals[next] == 0U) {
            break;
        }
        const uint32_t total = d.totals[next];
        d.totals[next] = 0;
        const uint32_t *own = d.own + (size_t)next * d.tokens;
        if (total < FEW && *codes > 0U) { /* from here on */
            token_bits = (token_bits == NULL) ? price_tokens(&d, *codes) : token_bits;
            if (token_bits == NULL) {
                tit_drop(d.own);
                return false;
            }
            map[next] = cheapest_code(token_bits, own, d.tokens, *codes);
            continue;
        }
        float best = (*codes < most) ? cost_together(own, none, d.tokens) : FLT_MAX;
        uint32_t code = *codes;
        for (uint32_t k = 0; k < *codes; ++k) {
            const float more = cost_together(d.sums + (size_t)k * d.tokens, own, d.tokens) - costs[k];
            if (more < best) {
                best = more;
                code = k;
            }
        }
        if (code == *codes) {
            costs[code] = 0.0F;
            *codes += 1U;
        }
        uint32_t *sums = d.sums + (size_t)code * d.tokens;
        for (uint32_t t = 0; t < d.tokens; ++t) {
            sums[t] += own[t];
        }
        costs[code] += best;
        map[next] = (uint8_t)code;
    }
    *codes = (*codes == 0U) ? 1U : *codes;
    tit_drop(token_bits);
    tit_drop(d.own);
    return true;
}

bool tit_group_contexts(tit_codes *codes, const tit_counts *counts, uint32_t contexts, bool has_copies) {
    const uint32_t shared = has_copies ? contexts - 1U : contexts;
    memset(codes->map, 0, sizeof codes->map);
    if (!tit_share_codes((const uint32_t (*)[TIT_TOKENS])counts->of, shared, TIT_MAX_CONTEXTS, codes->map,
                         &codes->count)) {
        return false;
    }
    if (has_copies) {
        codes->map[shared] = (uint8_t)codes->count++;
    }
    return true;
}

/*
 * The tokens as they are written. Those of lengths stand right behind those of the numbers that there are: the fewer
 * tokens, the smaller the tables of readers.
 */
typedef struct alphabet {
    uint32_t log_size;
    uint32_t first_length;
    uint32_t lengths;
} alphabet;

static alphabet choose_alphabet(const tit_codes *codes, const tit_counts *counts, uint32_t contexts,
                                const tit_stream_kind *kind) {
    const uint32_t border = kind->has_copies ? TIT_FIRST_LENGTH : TIT_TOKENS;
    uint32_t numbers = LEAST_FIRST_LENGTH;
    uint32_t end = border;
    for (uint32_t c = 0; c < contexts; ++c) {
        for (uint32_t t = numbers; t < border; ++t) {
            numbers = (counts->of[c][t] != 0U) ? t + 1U : numbers;
        }
        for (uint32_t t = end; t < TIT_TOKENS; ++t) {
            end = (counts->of[c][t] != 0U) ? t + 1U : end;
        }
    }
    alphabet a = {.log_size = LEAST_LOG_ALPHABET, .first_length = numbers, .lengths = end - border};
    for (uint32_t k = 0; k < codes->count; ++k) { /* no split may be larger */
        const uint32_t split = (kind->configs != NULL) ? kind->configs[k].split : kind->config.split;
        a.log_size = (split > a.log_size) ? split : a.log_size;
    }
    while (1U << a.log_size < numbers + a.lengths) {
        a.log_size += 1U;
    }
    return a;
}

/* Describes the codes one by one, each in an output of its own. */
typedef struct code_work {
    alphabet tokens;
    tit_codes *codes;
    const tit_counts *counts;
    uint32_t contexts;
    tit_bits *outputs;
    _Atomic bool failed;
} code_work;

static void put_code(void *context, uint32_t worker, uint32_t index) {
    code_work *w = context;
    (void)worker;
    const alphabet *a = &w->tokens;
    uint32_t sum[TIT_ANS_ALPHABET] = {0};
    for (uint32_t c = 0; c < w->contexts; ++c) {
        const uint32_t *own = w->counts->of[c];
        for (uint32_t t = 0; w->codes->map[c] == index && t < a->first_length; ++t) {
            sum[t] += own[t];
        }
        for (uint32_t i = 0; w->codes->map[c] == index && i < a->lengths; ++i) {
            sum[a->first_length + i] += own[TIT_FIRST_LENGTH + i];
        }
    }
    tit_ans_code *code = &w->codes->codes[index];
    if (!tit_put_ans_code(&w->outputs[index], sum, a->log_size, code)) {
        atomic_store(&w->failed, true);
    }
    for (uint32_t i = a->lengths; i-- > 0U;) { /* back to where symbols have them, the last first */
        code->symbols[TIT_FIRST_LENGTH + i] = code->symbols[a->first_length + i];
    }
}

static bool put_all_codes(tit_bits *out, tit_pool *pool, tit_codes *codes, const tit_counts *counts, uint32_t contexts,
                          alphabet tokens) {
    code_work w = {.tokens = tokens, .codes = codes, .counts = counts, .contexts = contexts};
    w.outputs = tit_new_zeroed(codes->count, sizeof *w.outputs);
    if (w.outputs == NULL) {
        return false;
    }
    tit_pool_run(pool, codes->count, put_code, &w);
    bool ok = !atomic_load(&w.failed);
    for (uint32_t k = 0; k < codes->count; ++k) {
        ok = ok && tit_put_bits(out, &w.outputs[k]);
        tit_drop(w.outputs[k].data);
    }
    tit_drop(w.outputs);
    return ok;
}

bool tit_put_codes(tit_bits *out, tit_pool *pool, tit_codes *codes, const tit_counts *counts, uint32_t contexts,
                   const tit_stream_kind *kind, tit_code_scratch *scratch) {
    static const tit_u32 first_length_field = {.offset = {224U, 512U, 4096U, 8U}, .bits = {0U, 0U, 0U, 15U}};
    codes->codes = tit_new(codes->count * sizeof *codes->codes + sizeof(uint32_t)); /* vectors read beyond the last */
    if (codes->codes == NULL || !tit_bits_reserve(out, 32U)) {
        return false;
    }
    const alphabet tokens = choose_alphabet(codes, counts, contexts, kind);
    tit_put(out, kind->has_copies ? 1U : 0U, 1U);
    if (kind->has_copies) {
        tit_put_u32(out, &first_length_field, tokens.first_length);
        tit_put(out, 0U, 2U); /* copies of at least three */
        if (!tit_put_uint_config(out, tit_length_config, LENGTH_LOG_ALPHABET)) {
            return false;
        }
    }
    if (kind->contexts > 1U && !tit_put_context_map(out, kind->map, kind->contexts, scratch)) {
        return false;
    }
    if (!tit_bits_reserve(out, 32U + (size_t)codes->count * 2U)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not prefix codes */
    tit_put(out, tokens.log_size - LEAST_LOG_ALPHABET, 2U);
    const uint32_t distances = kind->has_copies ? kind->map[kind->contexts - 1U] : UINT32_MAX;
    for (uint32_t k = 0; k < codes->count; ++k) {
        const tit_uint_config own = (kind->configs != NULL) ? kind->configs[k] : kind->config;
        if (!tit_put_uint_config(out, (k == distances) ? tit_distance_config : own, tokens.log_size)) {
            return false;
        }
    }
    return put_all_codes(out, pool, codes, counts, contexts, tokens);
}

/*
 * Writes up to TURNS symbols of each stream. The states come first and take turns, since each waits for memory that the
 * others do not wait for; what they send is put between the raw bits afterwards, one stream at a time.
 */
static inline __attribute__((always_inline)) void add_in_turns(tit_stream_end *streams, uint32_t count, uint32_t steps,
                                                               const tit_ans_code *const *code_of) {
    uint32_t sent[TIT_STREAMS_AT_ONCE][TURNS]; /* 16 bits, and how many of them count above */
    uint32_t states[TIT_STREAMS_AT_ONCE];
    const tit_symbol *items[TIT_STREAMS_AT_ONCE];
    for (uint32_t k = 0; k < count; ++k) {
        states[k] = streams[k].tail.state;
        streams[k].left -= steps;
        items[k] = streams[k].items + streams[k].left;
    }
    for (uint32_t i = steps; i-- > 0U;) {
        for (uint32_t k = 0; k < count; ++k) {
            const tit_symbol s = items[k][i];
            states[k] = tit_ans_step(code_of[tit_symbol_context(s)], tit_symbol_token(s), states[k], &sent[k][i]);
        }
    }
    for (uint32_t k = 0; k < count; ++k) {
        tit_tail tail = streams[k].tail; /* a copy that can stay in registers */
        for (uint32_t i = steps; i-- > 0U;) {
            const tit_symbol s = items[k][i];
            const uint32_t shift = sent[k][i] >> 16U;
            tit_tail_add(&tail, (uint64_t)s.extra << shift | (sent[k][i] & 0xFFFFU), tit_symbol_bits(s) + shift);
            tit_tail_flush(&tail);
        }
        tail.state = states[k];
        streams[k].tail = tail;
    }
}

static inline __attribute__((always_inline)) void add_steps(tit_stream_end *streams, uint32_t count, uint32_t steps,
                                                            const tit_ans_code *const *code_of) {
    switch (count) {
    case 4U:
        add_in_turns(streams, 4U, steps, code_of);
        break;
    case 3U:
        add_in_turns(streams, 3U, steps, code_of);
        break;
    case 2U:
        add_in_turns(streams, 2U, steps, code_of);
        break;
    default:
        add_in_turns(streams, 1U, steps, code_of);
    }
}

#if TIT_X86
TIT_AVX2 static void add_steps_avx2(tit_stream_end *streams, uint32_t count, uint32_t steps,
                                    const tit_ans_code *const *code_of) {
    add_steps(streams, count, steps, code_of);
}
#endif

/* Writes the same number of symbols of each stream. */
static void add_symbols(tit_stream_end *streams, uint32_t count, size_t left, const tit_ans_code *const *code_of) {
    while (left > 0U) {
        const uint32_t steps = (left < TURNS) ? (uint32_t)left : (uint32_t)TURNS;
        left -= steps;
#if TIT_X86
        if (tit_cpu_has_avx2()) {
            add_steps_avx2(streams, count, steps, code_of);
            continue;
        }
#endif
        add_steps(streams, count, steps, code_of);
    }
}

/* Streams that are taken one after the other, by several threads or by one. */
typedef struct stream_queue {
    tit_bits *const *out;
    const tit_symbols *const *symbols;
    uint32_t count;
    uint32_t at_once; /* that a thread writes */
    const tit_ans_code *code_of[TIT_MAX_CONTEXTS];
    tit_symbol_lanes lanes;
    bool has_lanes;
    _Atomic uint32_t next;
    _Atomic bool failed;
} stream_queue;

static void open_queue(stream_queue *q, tit_bits *const *out, const tit_codes *codes, const tit_symbols *const *symbols,
                       uint32_t count, uint32_t at_once) {
    *q = (stream_queue){.out = out, .symbols = symbols, .count = count, .at_once = at_once};
    for (uint32_t i = 0; i < TIT_MAX_CONTEXTS; ++i) {
        q->code_of[i] = &codes->codes[codes->map[i]];
    }
}

static size_t least(size_t a, size_t b) {
    return (a < b) ? a : b;
}

/* Fills up the streams of a thread, and ends those that are complete. Returns how many it has then. */
static uint32_t fill_up(stream_queue *q, tit_stream_end *streams, uint32_t count) {
    for (uint32_t k = 0; k < q->at_once;) {
        if (k < count && streams[k].left > 0U) {
            k += 1U;
            continue;
        }
        if (k < count) {
            tit_tail_add_state(&streams[k].tail);
            tit_tail_finish(&streams[k].tail);
            streams[k] = streams[--count];
            continue;
        }
        const uint32_t next = atomic_fetch_add_explicit(&q->next, 1U, memory_order_relaxed);
        if (next >= q->count) {
            break;
        }
        const tit_symbols *s = q->symbols[next];
        streams[count] = (tit_stream_end){.items = s->items, .left = s->count};
        if (!tit_tail_start(&streams[count].tail, q->out[next], 0U) ||
            !tit_tail_reserve(&streams[count].tail, least(s->count, AT_A_TIME) + TIT_SYMBOL_LANES + s->count / USUAL)) {
            atomic_store(&q->failed, true);
            return 0;
        }
        count += 1U;
        if (q->has_lanes && s->count % TIT_SYMBOL_LANES > 0U) { /* lanes write eight of each at a time */
            add_steps(&streams[k], 1U, (uint32_t)(s->count % TIT_SYMBOL_LANES), q->code_of);
        }
    }
    return count;
}

/* Writes symbols of the first streams until one of them is complete, or for a while. False without memory. */
static bool add_to_streams(const stream_queue *q, tit_stream_end *streams, uint32_t count) {
    const bool in_lanes = q->has_lanes && count >= LEAST_LANES;
    count = (in_lanes || count < TIT_STREAMS_AT_ONCE) ? count : TIT_STREAMS_AT_ONCE;
    size_t left = AT_A_TIME;
    for (uint32_t k = 0; k < count; ++k) {
        left = least(left, streams[k].left);
    }
    for (uint32_t k = 0; k < count; ++k) {
        if (!tit_tail_reserve(&streams[k].tail, left + 2U)) {
            return false;
        }
    }
#if TIT_VECTORS
    if (in_lanes) {
        tit_stream_end *lanes[TIT_SYMBOL_LANES] = {NULL};
        for (uint32_t k = 0; k < count; ++k) {
            lanes[k] = &streams[k];
        }
        tit_symbol_lanes_put(&q->lanes, lanes, left);
        return true;
    }
#endif
    add_symbols(streams, count, left, q->code_of);
    return true;
}

static void put_queue(void *context, uint32_t worker, uint32_t index) {
    stream_queue *q = context;
    tit_stream_end streams[TIT_SYMBOL_LANES];
    (void)worker;
    (void)index;
    for (uint32_t count = fill_up(q, streams, 0U); count > 0U; count = fill_up(q, streams, count)) {
        if (!add_to_streams(q, streams, count)) {
            atomic_store(&q->failed, true);
            return;
        }
    }
}

bool tit_put_streams(tit_bits *const *out, const tit_codes *codes, const tit_symbols *const *symbols, uint32_t count) {
    stream_queue q;
    open_queue(&q, out, codes, symbols, count, TIT_STREAMS_AT_ONCE);
    put_queue(&q, 0U, 0U);
    return !atomic_load(&q.failed);
}

bool tit_put_all_streams(tit_pool *pool, tit_bits *const *out, const tit_codes *codes,
                         const tit_symbols *const *symbols, uint32_t count) {
    const uint32_t threads = tit_pool_threads(pool);
    const uint32_t share = (count + threads - 1U) / threads;
    stream_queue q;
    open_queue(&q, out, codes, symbols, count, (share < TIT_STREAMS_AT_ONCE) ? share : TIT_STREAMS_AT_ONCE);
#if TIT_VECTORS
    if (tit_cpu_has_vectors() && share >= LEAST_LANES) {
        q.has_lanes = tit_symbol_lanes_open(&q.lanes, codes);
        q.at_once = (share < TIT_SYMBOL_LANES) ? share : TIT_SYMBOL_LANES;
        if (!q.has_lanes) {
            return false;
        }
    }
#endif
    tit_pool_run(pool, (count < threads) ? count : threads, put_queue, &q);
#if TIT_VECTORS
    if (q.has_lanes) {
        tit_symbol_lanes_close(&q.lanes);
    }
#endif
    return !atomic_load(&q.failed);
}

bool tit_put_symbols(tit_bits *out, const tit_codes *codes, const tit_symbols *symbols) {
    return tit_put_streams(&out, codes, &symbols, 1U);
}

void tit_free_codes(tit_codes *codes) {
    tit_drop(codes->codes);
    codes->codes = NULL;
}
