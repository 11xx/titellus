#include "cluster.h"

#include <string.h>

#include "cpu.h"
#include "logarithm.h"
#include "memory.h"

enum {
    LANES = 8,
    LOG_SCALE = 12,
    CODE_BITS = 12, /* about what a code takes beside its frequencies */
    TABLE_BITS = 4, /* and each symbol, beside half the logarithm of its frequency */
    CONTEXT_BITS = 3, /* that a context takes in the map when it does not have the code of its neighbour */
    ROUNDS = 2, /* in which contexts may choose again */
    UNSEEN_BITS = 13, /* of a token that a code does not have */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

/* What a cost is made of, summed up in lanes, so that vector code comes to the same bits. */
typedef struct cost_sums {
    uint32_t total[LANES];
    uint32_t used[LANES];
    float logs[LANES];
    float products[LANES];
} cost_sums;

static ALWAYS_INLINE void sum_costs(cost_sums *s, const uint32_t *restrict a, const uint32_t *restrict b) {
    uint32_t total[LANES] = {0};
    uint32_t used[LANES] = {0};
    float logs[LANES] = {0};
    float products[LANES] = {0};
    for (uint32_t t = 0; t < TIJ_TOKENS; t += LANES) {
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
TIT_AVX2 static void sum_costs_avx2(cost_sums *s, const uint32_t *a, const uint32_t *b) {
    sum_costs(s, a, b);
}
#endif

/* The cost of two sets of counts taken together. */
static float cost_together(const uint32_t *a, const uint32_t *b) {
    cost_sums s;
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        sum_costs_avx2(&s, a, b);
    } else {
        sum_costs(&s, a, b);
    }
#else
    sum_costs(&s, a, b);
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
    const float table = 0.5F * (logs + (float)used * ((float)LOG_SCALE - log_total));
    const float least = (float)used;
    return (float)total * log_total - products + ((table < least) ? least : table) +
           (float)(used * TABLE_BITS + CODE_BITS);
}

static const uint32_t no_counts[TIJ_TOKENS] = {0};

float tij_counts_cost(const uint32_t *counts) {
    return cost_together(counts, no_counts);
}

static void add_counts(uint32_t *sum, const uint32_t *more) {
    for (uint32_t t = 0; t < TIJ_TOKENS; ++t) {
        sum[t] += more[t];
    }
}

/* What is worked with. */
typedef struct clustering {
    const uint32_t *counts;
    uint32_t contexts;
    uint8_t *map;
    uint32_t *sums;
    uint32_t codes;
    float costs[TIJ_MOST_CODES];
    uint32_t *order; /* contexts that have numbers, those with the most first */
    uint32_t used;
} clustering;

static const uint32_t *counts_of(const clustering *c, uint32_t context) {
    return c->counts + (size_t)context * TIJ_TOKENS;
}

static uint32_t *sum_of(const clustering *c, uint32_t code) {
    return c->sums + (size_t)code * TIJ_TOKENS;
}

/* Sorts by numbers, which stand above the context. */
static void sort_down(uint64_t *keys, uint32_t count) {
    for (uint32_t step = count / 2U; step > 0U; step = (step == 2U) ? 1U : step * 5U / 11U) {
        for (uint32_t i = step; i < count; ++i) {
            const uint64_t key = keys[i];
            uint32_t at = i;
            for (; at >= step && keys[at - step] < key; at -= step) {
                keys[at] = keys[at - step];
            }
            keys[at] = key;
        }
    }
}

static bool order_contexts(clustering *c) {
    uint64_t *keys = tit_new((size_t)c->contexts * sizeof *keys);
    c->order = tit_new((size_t)c->contexts * sizeof *c->order);
    if (keys == NULL || c->order == NULL) {
        tit_drop(keys);
        return false;
    }
    for (uint32_t i = 0; i < c->contexts; ++i) {
        const uint32_t *counts = counts_of(c, i);
        uint64_t total = 0;
        for (uint32_t t = 0; t < TIJ_TOKENS; ++t) {
            total += counts[t];
        }
        if (total > 0U) {
            keys[c->used++] = total << 24U | ((1U << 24U) - 1U - i);
        }
    }
    sort_down(keys, c->used);
    for (uint32_t i = 0; i < c->used; ++i) {
        c->order[i] = (1U << 24U) - 1U - (uint32_t)(keys[i] & ((1U << 24U) - 1U));
    }
    tit_drop(keys);
    return true;
}

/* Gives each context the code that it makes the least dearer, or one of its own. */
static void share_out(clustering *c) {
    for (uint32_t i = 0; i < c->used; ++i) {
        const uint32_t *own = counts_of(c, c->order[i]);
        float best = (c->codes < TIJ_MOST_CODES) ? cost_together(own, no_counts) + (float)CONTEXT_BITS : 1e30F;
        uint32_t code = c->codes;
        for (uint32_t k = 0; k < c->codes; ++k) {
            const float more = cost_together(sum_of(c, k), own) - c->costs[k];
            if (more < best) {
                best = more;
                code = k;
            }
        }
        if (code == c->codes) {
            c->codes += 1U;
        }
        add_counts(sum_of(c, code), own);
        c->costs[code] = cost_together(sum_of(c, code), no_counts);
        c->map[c->order[i]] = (uint8_t)code;
    }
}

/* What a token takes in each code. */
static void price_tokens(const clustering *c, float *prices) {
    for (uint32_t k = 0; k < c->codes; ++k) {
        const uint32_t *sum = sum_of(c, k);
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIJ_TOKENS; ++t) {
            total += sum[t];
        }
        const float log_total = (total > 0U) ? tit_log2(total) : 0.0F;
        for (uint32_t t = 0; t < TIJ_TOKENS; ++t) {
            prices[(size_t)t * TIJ_MOST_CODES + k] =
                (sum[t] > 0U) ? log_total - tit_log2(sum[t]) : (float)UNSEEN_BITS + log_total * 0.25F;
        }
    }
}

/* Lets each context choose again among the codes as they have become. */
static void choose_again(clustering *c, float *prices) {
    price_tokens(c, prices);
    const uint32_t lanes = (c->codes + LANES - 1U) / LANES * LANES;
    for (uint32_t i = 0; i < c->used; ++i) {
        const uint32_t *own = counts_of(c, c->order[i]);
        float costs[TIJ_MOST_CODES] = {0};
        for (uint32_t t = 0; t < TIJ_TOKENS; ++t) {
            const float *price = prices + (size_t)t * TIJ_MOST_CODES;
            const float count = (float)own[t];
            for (uint32_t k = 0; own[t] != 0U && k < lanes; ++k) {
                costs[k] += count * price[k];
            }
        }
        uint32_t best = c->map[c->order[i]];
        for (uint32_t k = 0; k < c->codes; ++k) {
            best = (costs[k] < costs[best]) ? k : best;
        }
        c->map[c->order[i]] = (uint8_t)best;
    }
    memset(c->sums, 0, (size_t)c->codes * TIJ_TOKENS * sizeof *c->sums);
    for (uint32_t i = 0; i < c->used; ++i) {
        add_counts(sum_of(c, c->map[c->order[i]]), counts_of(c, c->order[i]));
    }
    for (uint32_t k = 0; k < c->codes; ++k) {
        c->costs[k] = cost_together(sum_of(c, k), no_counts);
    }
}

/* Puts two codes together as long as that saves something. */
static void merge(clustering *c) {
    uint8_t now[TIJ_MOST_CODES];
    for (uint32_t k = 0; k < c->codes; ++k) {
        now[k] = (uint8_t)k;
    }
    for (uint32_t a = c->codes; a-- > 0U;) {
        float best = 0.0F;
        uint32_t with = a;
        for (uint32_t b = 0; b < c->codes; ++b) {
            if (b == a || now[b] != b) {
                continue;
            }
            const float more = cost_together(sum_of(c, a), sum_of(c, b)) - c->costs[a] - c->costs[b];
            if (more < best) {
                best = more;
                with = b;
            }
        }
        if (with != a) {
            add_counts(sum_of(c, with), sum_of(c, a));
            c->costs[with] = cost_together(sum_of(c, with), no_counts);
            now[a] = (uint8_t)with;
        }
    }
    for (uint32_t i = 0; i < c->used; ++i) {
        uint8_t code = c->map[c->order[i]];
        while (now[code] != code) {
            code = now[code];
        }
        c->map[c->order[i]] = code;
    }
}

/* Numbers the codes in the order in which they first occur. Contexts without numbers take that of their neighbour. */
static bool number_codes(clustering *c) {
    uint32_t *sums = tit_new((size_t)TIJ_MOST_CODES * TIJ_TOKENS * sizeof *sums);
    bool *has_numbers = tit_new_zeroed(c->contexts, sizeof *has_numbers);
    if (sums == NULL || has_numbers == NULL) {
        tit_drop(sums);
        tit_drop(has_numbers);
        return false;
    }
    for (uint32_t i = 0; i < c->used; ++i) {
        has_numbers[c->order[i]] = true;
    }
    uint8_t number[TIJ_MOST_CODES];
    memset(number, 0xFF, sizeof number);
    uint32_t count = 0;
    uint8_t last = 0;
    for (uint32_t i = 0; i < c->contexts; ++i) {
        if (has_numbers[i]) {
            const uint8_t code = c->map[i];
            if (number[code] == 0xFFU) {
                memcpy(sums + (size_t)count * TIJ_TOKENS, sum_of(c, code), TIJ_TOKENS * sizeof *sums);
                number[code] = (uint8_t)count++;
            }
            last = number[code];
        }
        c->map[i] = last;
    }
    memcpy(c->sums, sums, (size_t)count * TIJ_TOKENS * sizeof *sums);
    c->codes = count;
    tit_drop(sums);
    tit_drop(has_numbers);
    return true;
}

bool tij_cluster(const uint32_t *counts, uint32_t contexts, uint8_t *map, uint32_t *sums, uint32_t *codes) {
    clustering c = {.counts = counts, .contexts = contexts, .map = map, .sums = sums};
    memset(map, 0, contexts);
    memset(sums, 0, (size_t)TIJ_MOST_CODES * TIJ_TOKENS * sizeof *sums);
    float *prices = tit_new_zeroed((size_t)TIJ_TOKENS * TIJ_MOST_CODES, sizeof *prices);
    bool ok = prices != NULL && order_contexts(&c);
    if (ok && c.used > 0U) {
        share_out(&c);
        for (uint32_t i = 0; i < ROUNDS; ++i) {
            choose_again(&c, prices);
        }
        merge(&c);
        ok = number_codes(&c);
    }
    *codes = (c.codes == 0U) ? 1U : c.codes;
    tit_drop(prices);
    tit_drop(c.order);
    return ok;
}
