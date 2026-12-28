#include "ans.h"

#include "logarithm.h"
#include "memory.h"

#include "logarithm.h"

enum {
    LOG_RUN = 13, /* in place of a logarithm: repeats the frequency before it */
    MIN_RUN = 4,
    MIN_ALPHABET = 3,
    EXACT = 13, /* frequencies are written with all their bits */
    COARSE = 5,
    SYMBOL_BYTES = 5, /* at most, with its raw bits */
    GAP = 24, /* words are stored whole, so the two ends of a stream must not meet */
};

/* The code of each logarithm of a frequency, rounded down and plus one; 0 is a symbol that never comes. */
static const tit_prefix_code log_codes[LOG_RUN + 1] = {
    {17U, 5U}, {11U, 4U}, {15U, 4U}, {3U, 4U}, {9U, 4U},  {7U, 4U}, {4U, 3U},
    {2U, 3U},  {5U, 3U},  {6U, 3U},  {0U, 3U}, {33U, 6U}, {1U, 7U}, {65U, 7U},
};

static uint32_t floor_log2(uint32_t v) {
    return 31U - (uint32_t)__builtin_clz(v);
}

static void put_small(tit_bits *w, uint32_t value) {
    if (value == 0U) {
        tit_put(w, 0U, 1U);
        return;
    }
    uint32_t n = floor_log2(value);
    tit_put(w, 1U | n << 1U | (uint64_t)(value - (1U << n)) << 4U, 4U + n);
}

/* The symbols that occur, in their order. */
typedef struct symbol_list {
    uint32_t count;
    uint8_t items[TIT_ANS_ALPHABET];
} symbol_list;

static uint32_t most_frequent(const uint32_t *freq, const symbol_list *list) {
    uint32_t best = list->items[0];
    for (uint32_t i = 1; i < list->count; ++i) {
        best = (freq[list->items[i]] > freq[best]) ? list->items[i] : best;
    }
    return best;
}

/* Every symbol that occurs keeps a frequency of at least one; the most frequent ones pay for it. */
static void scale_counts(const uint32_t *counts, const symbol_list *list, uint32_t *freq) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        total += counts[list->items[i]];
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint32_t s = list->items[i];
        const uint32_t scaled = (uint32_t)(((uint64_t)counts[s] * TIT_ANS_SCALE + total / 2U) / total);
        freq[s] = (scaled == 0U) ? 1U : scaled;
        sum += freq[s];
    }
    if (sum < TIT_ANS_SCALE) {
        freq[most_frequent(freq, list)] += TIT_ANS_SCALE - sum;
    }
    for (; sum > TIT_ANS_SCALE; --sum) {
        freq[most_frequent(freq, list)] -= 1U;
    }
}

/* The bits behind the first of a frequency that are written; the others are 0. exactness is from 0 to EXACT. */
static uint32_t kept_bits(uint32_t whole, uint32_t exactness) {
    const uint32_t less = (TIT_ANS_LOG_SCALE - whole) / 2U;
    const uint32_t kept = (exactness > less) ? exactness - less : 0U;
    return (kept < whole) ? kept : whole;
}

/* How the frequencies of a code are written, and what this and the numbers take. */
typedef struct table_plan {
    uint32_t freq[TIT_ANS_ALPHABET]; /* of the symbols in the list, but not of the implied one */
    uint32_t implied; /* its frequency is what the others leave */
    uint32_t implied_freq;
    uint32_t implied_log; /* what stands for it: larger than those before it, and no smaller than those behind */
    uint32_t exactness;
    float bits; /* without those that every plan takes, so that it only serves to compare plans */
} table_plan;

/* Rounds the frequencies to what is written of them; false when nothing is left for the implied one. */
static bool plan_table(table_plan *p, const uint32_t *counts, const uint32_t *freq, const symbol_list *list,
                       uint32_t exactness) {
    p->exactness = exactness;
    p->implied = most_frequent(freq, list);
    p->implied_log = 0;
    p->bits = 0.0F;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint32_t s = list->items[i];
        if (s == p->implied) {
            continue;
        }
        const uint32_t whole = floor_log2(freq[s]);
        const uint32_t kept = kept_bits(whole, exactness);
        const uint32_t dropped = whole - kept;
        uint32_t rounded = (freq[s] + (1U << dropped >> 1U)) >> dropped << dropped;
        if (rounded >> (whole + 1U) != 0U) {
            rounded = freq[s] >> dropped << dropped;
        }
        p->freq[i] = rounded;
        sum += rounded;
        const uint32_t least = (s < p->implied) ? whole + 1U : whole;
        p->implied_log = (least > p->implied_log) ? least : p->implied_log;
        p->bits += (float)kept - (float)counts[s] * tit_log2(rounded);
    }
    if (sum >= TIT_ANS_SCALE || p->implied_log >= TIT_ANS_LOG_SCALE) {
        return false;
    }
    p->implied_freq = TIT_ANS_SCALE - sum;
    const uint32_t own = floor_log2(p->implied_freq);
    p->implied_log = (own > p->implied_log) ? own : p->implied_log;
    p->bits -= (float)counts[p->implied] * tit_log2(p->implied_freq);
    return true;
}

static void put_table(tit_bits *w, const table_plan *p, const uint32_t *freq, const symbol_list *list) {
    const uint32_t v = p->exactness + 1U;
    const uint32_t width = floor_log2(v);
    const uint32_t last = list->items[list->count - 1U];
    const uint32_t alphabet = (last < MIN_ALPHABET) ? MIN_ALPHABET : last + 1U;
    tit_put(w, 0U, 2U); /* neither a short list nor all alike */
    tit_put(w, (1U << width) - 1U, (width < 3U) ? width + 1U : 3U);
    tit_put(w, v - (1U << width), width);
    put_small(w, alphabet - MIN_ALPHABET);
    uint32_t s = 0;
    for (uint32_t i = 0; i <= list->count; ++i) {
        const uint32_t next = (i < list->count) ? list->items[i] : alphabet;
        const uint32_t zeros = next - s;
        const bool run = zeros > MIN_RUN;
        for (uint32_t k = 0; k < (run ? 1U : zeros); ++k) {
            tit_put(w, log_codes[0].bits, log_codes[0].len);
        }
        if (run) {
            tit_put(w, log_codes[LOG_RUN].bits, log_codes[LOG_RUN].len);
            put_small(w, zeros - 1U - MIN_RUN);
        }
        if (i < list->count) {
            const uint32_t whole = (next == p->implied) ? p->implied_log : floor_log2(freq[next]);
            tit_put(w, log_codes[whole + 1U].bits, log_codes[whole + 1U].len);
        }
        s = next + 1U;
    }
    for (uint32_t i = 0; i < list->count; ++i) {
        s = list->items[i];
        if (s != p->implied) {
            const uint32_t whole = floor_log2(freq[s]);
            const uint32_t kept = kept_bits(whole, p->exactness);
            tit_put(w, (freq[s] - (1U << whole)) >> (whole - kept), kept);
        }
    }
}

/* Writes the frequencies as exactly as pays for the numbers that will use them, and changes them to what is written. */
static void put_frequencies(tit_bits *w, const uint32_t *counts, uint32_t *freq, const symbol_list *list) {
    if (list->count == 1U) {
        tit_put(w, 1U, 2U);
        put_small(w, list->items[0]);
        return;
    }
    table_plan plans[2];
    uint32_t best = 0;
    bool found = false;
    for (uint32_t exactness = EXACT; exactness >= COARSE; exactness -= 2U) {
        table_plan *plan = &plans[1U - best];
        if (plan_table(plan, counts, freq, list, exactness) && (!found || plan->bits < plans[best].bits)) {
            best = 1U - best;
            found = true;
        }
    }
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint32_t s = list->items[i];
        freq[s] = (s == plans[best].implied) ? plans[best].implied_freq : plans[best].freq[i];
    }
    put_table(w, &plans[best], freq, list);
}

/*
 * Shares the states out as the format prescribes: each symbol starts in a slot of its own, and what does not fit goes
 * to slots with room, the last such symbol and the last such slot first.
 */
static void share_places(const uint32_t *freq, uint32_t log_alphabet, tit_ans_code *code) {
    const uint32_t slots = 1U << log_alphabet;
    const uint32_t slot_size = TIT_ANS_SCALE >> log_alphabet;
    uint32_t left[TIT_ANS_ALPHABET];
    uint16_t guest[TIT_ANS_ALPHABET] = {0};
    uint32_t guest_first[TIT_ANS_ALPHABET] = {0};
    uint16_t roomy[TIT_ANS_ALPHABET];
    uint16_t crowded[TIT_ANS_ALPHABET];
    uint32_t roomy_count = 0;
    uint32_t crowded_count = 0;
    for (uint32_t s = 0; s < slots; ++s) {
        left[s] = freq[s];
        if (freq[s] == TIT_ANS_SCALE) {
            for (uint32_t i = 0; i < TIT_ANS_SCALE; ++i) {
                code->places[i] = (uint16_t)i;
            }
            return;
        }
        if (freq[s] > slot_size) {
            crowded[crowded_count++] = (uint16_t)s;
        } else if (freq[s] < slot_size) {
            roomy[roomy_count++] = (uint16_t)s;
        }
    }
    while (crowded_count > 0U) {
        uint16_t from = crowded[--crowded_count];
        uint16_t to = roomy[--roomy_count];
        left[from] -= slot_size - left[to];
        guest[to] = from;
        guest_first[to] = left[from];
        if (left[from] < slot_size) {
            roomy[roomy_count++] = from;
        } else if (left[from] > slot_size) {
            crowded[crowded_count++] = from;
        }
    }
    for (uint32_t s = 0; s < slots; ++s) {
        uint16_t *own = code->places + code->symbols[s].first;
        uint16_t *others = code->places + code->symbols[guest[s]].first + guest_first[s];
        for (uint32_t i = 0; i < left[s]; ++i) {
            own[i] = (uint16_t)(s * slot_size + i);
        }
        for (uint32_t i = left[s]; i < slot_size; ++i) {
            others[i - left[s]] = (uint16_t)(s * slot_size + i);
        }
    }
}

bool tit_put_ans_code(tit_bits *w, const uint32_t *counts, uint32_t log_alphabet, tit_ans_code *code) {
    const uint32_t symbols = 1U << log_alphabet;
    uint32_t freq[TIT_ANS_ALPHABET] = {0};
    if (!tit_bits_reserve(w, 64U + (size_t)symbols * 4U)) {
        return false;
    }
    symbol_list list = {0};
    for (uint32_t s = 0; s < symbols; ++s) {
        list.items[list.count] = (uint8_t)s;
        list.count += (uint32_t)(counts[s] != 0U);
    }
    list.count += (uint32_t)(list.count == 0U); /* a code that nothing uses knows one symbol */
    if (counts[list.items[0]] == 0U) {
        list.items[0] = 0;
        freq[0] = TIT_ANS_SCALE;
    } else {
        scale_counts(counts, &list, freq);
    }
    put_frequencies(w, counts, freq, &list);
    uint32_t first = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        code->symbols[s] = (tit_ans_symbol){.freq = freq[s], .first = first};
        if (freq[s] != 0U) {
            code->symbols[s].reciprocal = ((UINT64_C(1) << (32 + TIT_ANS_LOG_SCALE)) + freq[s] - 1U) / freq[s];
        }
        first += freq[s];
    }
    share_places(freq, log_alphabet, code);
    return true;
}

bool tit_tail_start(tit_tail *t, tit_bits *out, size_t bytes) {
    if (!tit_bits_reserve(out, bytes + 2U * GAP)) {
        return false;
    }
    *t = (tit_tail){.out = out, .at = out->data + out->capacity, .state = TIT_ANS_INITIAL};
    return true;
}

bool tit_tail_reserve(tit_tail *t, size_t symbols) {
    tit_bits *out = t->out;
    const size_t need = symbols * SYMBOL_BYTES + GAP;
    if ((size_t)(t->at - out->data) >= out->len + need) {
        return true;
    }
    const size_t used = out->capacity - (size_t)(t->at - out->data);
    const size_t capacity = out->len + used + used / 4U + need;
    uint8_t *grown = tit_new(capacity);
    if (grown == NULL) {
        return false;
    }
    memcpy(grown, out->data, out->len);
    memcpy(grown + capacity - used, t->at, used);
    tit_drop(out->data);
    out->data = grown;
    out->capacity = capacity;
    t->at = grown + capacity - used;
    return true;
}

void tit_tail_add_state(tit_tail *t) {
    tit_tail_flush(t);
    tit_tail_add(t, t->state, 32U);
    tit_tail_flush(t);
}

void tit_tail_finish(tit_tail *t) {
    tit_bits *out = t->out;
    const uint8_t *from = t->at;
    const uint8_t *end = out->data + out->capacity;
    assert(from >= out->data + out->len + GAP);
    tit_put(out, t->bits & ((1U << t->count) - 1U), t->count);
    for (; end - from >= 4; from += 4) {
        uint32_t word;
        memcpy(&word, from, sizeof word);
        tit_put(out, word, 32U);
    }
    for (; from < end; ++from) {
        tit_put(out, *from, 8U);
    }
}
