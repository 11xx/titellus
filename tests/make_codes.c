#include "make_codes.h"

#include <string.h>

#include "read_codes.h"
#include "tree.h"

#include "check.h"

enum {
    MOST_SHORT_CODES = 8,
    COPY_TRIES = 5,
    CONFIG_TRIES = 12,
};

void maker_open(maker *m, uint64_t seed, uint32_t rough) {
    memset(m, 0, sizeof *m);
    m->state = seed * UINT64_C(0x9E3779B97F4A7C15) + 1U;
    m->rough = rough;
    tit_guard_init(&m->guard, SIZE_MAX, NULL);
    tit_guard_start(&m->guard, INT64_MAX);
}

void maker_close(maker *m) {
    while (m->blocks != NULL) {
        make_block *next = m->blocks->next;
        free(m->blocks);
        m->blocks = next;
    }
}

void *make_alloc(maker *m, size_t count, size_t size) {
    const size_t front = 64U;
    make_block *b = calloc(1U, front + (count + 1U) * size);
    CHECK(b != NULL);
    b->next = m->blocks;
    m->blocks = b;
    return (uint8_t *)b + front;
}

uint32_t make_pick(maker *m, uint32_t count) {
    m->state += UINT64_C(0x9E3779B97F4A7C15);
    uint64_t v = m->state;
    v = (v ^ v >> 30U) * UINT64_C(0xBF58476D1CE4E5B9);
    v = (v ^ v >> 27U) * UINT64_C(0x94D049BB133111EB);
    return (uint32_t)(((v ^ v >> 31U) >> 32U) * count >> 32U);
}

bool make_chance(maker *m, uint32_t one_in) {
    return make_pick(m, one_in) == 0U;
}

uint32_t make_damage(maker *m, uint32_t value) {
    if (m->rough == 0U || !make_chance(m, m->rough)) {
        return value;
    }
    switch (make_pick(m, 5U)) {
    case 0:
        return value + 1U;
    case 1:
        return value - 1U;
    case 2:
        return value ^ 1U << make_pick(m, 32U);
    case 3:
        return UINT32_MAX >> make_pick(m, 32U);
    default:
        return make_pick(m, 300U);
    }
}

void make_put(maker *m, tit_bits *w, uint32_t value, uint32_t bits) {
    CHECK(tit_bits_reserve(w, TIT_BITS_SLACK));
    value = make_damage(m, value);
    tit_put(w, value & (uint32_t)((UINT64_C(1) << bits) - 1U), bits);
}

void make_put_u32(maker *m, tit_bits *w, const tit_u32 *field, uint32_t value) {
    uint32_t fitting[4];
    uint32_t count = 0;
    for (uint32_t i = 0; i < 4U; ++i) {
        if (value >= field->offset[i] && (uint64_t)value - field->offset[i] < UINT64_C(1) << field->bits[i]) {
            fitting[count++] = i;
        }
    }
    CHECK(count > 0U);
    const uint32_t way = fitting[make_pick(m, count)];
    make_put(m, w, way, 2U);
    make_put(m, w, value - field->offset[way], field->bits[way]);
}

void make_put_u64(maker *m, tit_bits *w, uint32_t value) {
    if (value == 0U) {
        make_put(m, w, 0U, 2U);
    } else if (value <= 16U) {
        make_put(m, w, 1U | (value - 1U) << 2U, 6U);
    } else {
        make_put(m, w, 2U | (value - 17U) << 2U, 10U);
    }
}

void make_append(maker *m, tit_bits *w, const tit_bits *more) {
    (void)m;
    CHECK(tit_bits_reserve(w, more->len + TIT_BITS_SLACK));
    for (size_t i = 0; i < more->len; ++i) {
        tit_put(w, more->data[i], 8U);
    }
    tit_put(w, more->bits, more->count);
}

void make_add(maker *m, make_numbers *list, uint32_t context, uint32_t value) {
    if (list->count == list->capacity) {
        const uint32_t capacity = list->capacity * 2U + 256U;
        make_number *items = make_alloc(m, capacity, sizeof *items);
        if (list->count > 0U) {
            memcpy(items, list->items, list->count * sizeof *items);
        }
        list->items = items;
        list->capacity = capacity;
    }
    list->items[list->count++] = (make_number){.context = context, .value = make_damage(m, value)};
}

static uint32_t match_length(const make_numbers *list, uint32_t at, uint32_t distance) {
    uint32_t length = 0;
    while (at + length < list->count) {
        if (list->items[at + length].value != list->items[at + length - distance].value) {
            break;
        }
        length += 1U;
    }
    return length;
}

static uint32_t distance_value(maker *m, uint32_t distance, uint32_t width) {
    if (width == 0U) {
        return distance - 1U;
    }
    const uint32_t start = make_pick(m, TIT_NEAR_DISTANCES);
    for (uint32_t i = 0; i < TIT_NEAR_DISTANCES && !make_chance(m, 200U); ++i) {
        const uint32_t value = (start + i) % TIT_NEAR_DISTANCES;
        if (tit_copy_distance(value, width) == distance) {
            return value;
        }
    }
    return distance + TIT_NEAR_DISTANCES - 1U;
}

/* Replaces what repeats by copies, not always the longest ones. Some readers want no copy before the first number. */
static void find_copies(maker *m, make_numbers *list, bool only_last, bool copies, uint32_t min_length) {
    list->steps = make_alloc(m, list->count, sizeof *list->steps);
    list->step_count = 0;
    for (uint32_t at = 0; at < list->count;) {
        make_number step = list->items[at];
        uint32_t length = 0;
        for (uint32_t i = 0; copies && at > 0U && i < (only_last ? 1U : (uint32_t)COPY_TRIES); ++i) {
            uint32_t distance = (i == 0U) ? 1U : (i == 1U) ? list->width + make_pick(m, 3U) : make_pick(m, at + 1U);
            distance = (distance == 0U || distance > at) ? 1U : distance;
            const uint32_t found = match_length(list, at, distance);
            if (found >= min_length && found > length) {
                length = make_chance(m, 4U) ? min_length + make_pick(m, found - min_length + 1U) : found;
                step.distance = !only_last ? distance_value(m, distance, list->width) : (list->width > 0U) ? 1U : 0U;
            }
        }
        if (length > 0U) {
            step.is_copy = true;
            step.value = length;
        }
        list->steps[list->step_count++] = step;
        at += step.is_copy ? length : 1U;
    }
}

/* Any way to cut numbers into tokens that keeps the largest token below a limit. */
static tit_uint_config pick_config(maker *m, uint32_t log_alphabet, uint32_t largest, uint32_t limit,
                                   int32_t low_bits) {
    for (uint32_t i = 0; i < CONFIG_TRIES; ++i) {
        const uint32_t split = make_pick(m, log_alphabet);
        const uint32_t msb = make_pick(m, split + 1U);
        const uint32_t lsb = (low_bits >= 0) ? (uint32_t)low_bits : make_pick(m, split - msb + 1U);
        if (msb + lsb > split) {
            continue;
        }
        const tit_uint_config c = {.split = (uint8_t)split, .msb = (uint8_t)msb, .lsb = (uint8_t)lsb};
        if (tit_tokenize(c, largest | ((largest == 0U) ? 0U : (UINT32_MAX >> __builtin_clz(largest)))).token < limit) {
            return c;
        }
    }
    return (tit_uint_config){0};
}

static void pick_map(maker *m, make_codes *c) {
    const uint32_t contexts = c->contexts + (c->copies ? 1U : 0U);
    uint32_t codes = 1U + make_pick(m, make_chance(m, 3U) ? (uint32_t)MAKE_CODES : 4U);
    codes = (codes > contexts) ? contexts : codes;
    c->map = make_alloc(m, contexts, 1U);
    int32_t number[MAKE_CODES];
    memset(number, 0xFF, sizeof number);
    c->count = 0;
    for (uint32_t i = 0; i < contexts; ++i) {
        const uint32_t k = make_pick(m, codes);
        number[k] = (number[k] < 0) ? (int32_t)c->count++ : number[k];
        c->map[i] = (uint8_t)number[k];
    }
}

static void pick_shape(maker *m, uint32_t contexts, const make_rules *rules, make_codes *c) {
    static const uint32_t firsts[4] = {224U, 512U, 4000U, 40U};
    *c = (make_codes){.contexts = contexts, .copies = make_chance(m, 2U), .is_prefix = make_chance(m, 2U)};
    c->copies = (c->copies || rules->repeats_last) && !rules->has_no_copies;
    c->is_prefix = (c->is_prefix && !rules->suits_lanes) || rules->suits_levels;
    c->log_alphabet = c->is_prefix ? 12U : 6U + make_pick(m, 3U);
    c->first_length = MAKE_ALPHABET;
    if (c->copies) {
        c->first_length = c->is_prefix ? firsts[make_pick(m, 4U)] : firsts[make_pick(m, 2U) * 3U];
        c->first_length += (c->first_length == 40U || c->first_length == 4000U) ? make_pick(m, 50U) : 0U;
        c->log_alphabet = c->is_prefix ? 12U : (c->first_length == 224U) ? 8U : 7U + make_pick(m, 2U);
        c->min_length = 3U + make_pick(m, make_chance(m, 4U) ? 40U : 5U);
    }
    pick_map(m, c);
}

typedef struct make_token {
    uint32_t code;
    tit_token token;
} make_token;

/* One token for a number, two for a copy. */
static uint32_t tokens_of(const make_codes *c, const make_number *step, make_token *to) {
    to[0].code = c->map[step->context];
    if (!step->is_copy) {
        to[0].token = tit_tokenize(c->codes[to[0].code].config, step->value);
        return 1U;
    }
    to[0].token = tit_tokenize(c->length_config, step->value - c->min_length);
    to[0].token.token += c->first_length;
    to[1].code = c->map[c->contexts];
    to[1].token = tit_tokenize(c->codes[to[1].code].config, step->distance);
    return 2U;
}

static void pick_configs(maker *m, make_numbers *const *lists, uint32_t count, int32_t low_bits, make_codes *c) {
    uint32_t largest[MAKE_CODES] = {0};
    uint32_t longest = 0;
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t k = 0; k < lists[i]->step_count; ++k) {
            const make_number *s = &lists[i]->steps[k];
            uint32_t *here = &largest[c->map[s->is_copy ? c->contexts : s->context]];
            const uint32_t value = s->is_copy ? s->distance : s->value;
            *here = (value > *here) ? value : *here;
            longest = (s->is_copy && s->value > longest) ? s->value : longest;
        }
    }
    const uint32_t alphabet = 1U << c->log_alphabet;
    for (uint32_t i = 0; i < c->count; ++i) {
        const uint32_t limit = (c->first_length < alphabet) ? c->first_length : alphabet;
        c->codes[i].config = pick_config(m, c->log_alphabet, largest[i], limit, low_bits);
    }
    if (c->copies) {
        c->length_config = pick_config(m, 8U, longest, alphabet - c->first_length, -1);
    }
}

static void put_map(maker *m, tit_bits *w, const make_codes *c) {
    const uint32_t contexts = c->contexts + (c->copies ? 1U : 0U);
    if (contexts == 1U) {
        return;
    }
    if (c->count <= MOST_SHORT_CODES || contexts > MAKE_ALPHABET) {
        CHECK(tit_put_context_map(w, c->map, contexts, &m->scratch));
        return;
    }
    make_numbers list = {0};
    uint8_t recent[MAKE_CODES];
    const bool counts_recent = make_chance(m, 2U);
    for (uint32_t i = 0; i < MAKE_CODES; ++i) {
        recent[i] = (uint8_t)i;
    }
    for (uint32_t i = 0; i < contexts; ++i) {
        uint32_t place = 0;
        while (recent[place] != c->map[i]) {
            place += 1U;
        }
        make_add(m, &list, 0U, counts_recent ? place : c->map[i]);
        memmove(recent + 1, recent, place);
        recent[0] = c->map[i];
    }
    make_put(m, w, 0U, 1U);
    make_put(m, w, counts_recent ? 1U : 0U, 1U);
    make_put_numbers(m, w, &list, 1U);
}

static void put_tables(maker *m, tit_bits *w, make_numbers *const *lists, uint32_t count, make_codes *c) {
    uint32_t *freq = make_alloc(m, (size_t)c->count << c->log_alphabet, sizeof *freq);
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t k = 0; k < lists[i]->step_count; ++k) {
            make_token tokens[2];
            const uint32_t used = tokens_of(c, &lists[i]->steps[k], tokens);
            for (uint32_t t = 0; t < used; ++t) {
                CHECK(tokens[t].token.token < 1U << c->log_alphabet);
                freq[(tokens[t].code << c->log_alphabet) + tokens[t].token.token] += 1U;
            }
        }
    }
    const uint32_t alphabet = 1U << c->log_alphabet;
    for (uint32_t i = 0; i < c->count && c->is_prefix; ++i) {
        CHECK(tit_put_alphabet_size(w, tit_alphabet_size(freq + (size_t)i * alphabet, alphabet)));
    }
    for (uint32_t i = 0; i < c->count; ++i) {
        const uint32_t *f = freq + (size_t)i * alphabet;
        if (c->is_prefix) {
            c->codes[i].prefix = make_alloc(m, alphabet, sizeof *c->codes[i].prefix);
            tit_build_code(f, alphabet, c->codes[i].prefix, &m->scratch);
            CHECK(tit_put_code(w, f, c->codes[i].prefix, tit_alphabet_size(f, alphabet), &m->scratch));
        } else {
            uint32_t any[TIT_ANS_ALPHABET] = {0};
            memcpy(any, f, alphabet * sizeof *f);
            any[0] += (tit_alphabet_size(f, alphabet) == 1U) ? 1U : 0U;
            c->codes[i].ans = make_alloc(m, 1U, sizeof *c->codes[i].ans);
            CHECK(tit_put_ans_code(w, any, c->log_alphabet, c->codes[i].ans));
        }
    }
}

/* Gives twins the same code, and leaves out codes that nothing uses any more. */
static void join_twins(const uint32_t *twins, make_codes *c) {
    uint8_t numbers[MAKE_CODES];
    memset(numbers, UINT8_MAX, sizeof numbers);
    c->count = 0;
    for (uint32_t i = 0; i < c->contexts + (c->copies ? 1U : 0U); ++i) {
        const uint8_t old = (i < c->contexts && twins[i] < i) ? UINT8_MAX : c->map[i];
        if (old == UINT8_MAX) {
            c->map[i] = c->map[twins[i]];
            continue;
        }
        numbers[old] = (numbers[old] == UINT8_MAX) ? (uint8_t)c->count++ : numbers[old];
        c->map[i] = numbers[old];
    }
}

void make_put_codes(maker *m, tit_bits *w, make_numbers *const *lists, uint32_t count, uint32_t contexts,
                    const make_rules *rules, make_codes *codes) {
    static const tit_u32 first_field = {.offset = {224U, 512U, 4096U, 8U}, .bits = {0U, 0U, 0U, 15U}};
    static const tit_u32 min_field = {.offset = {3U, 4U, 5U, 9U}, .bits = {0U, 0U, 2U, 8U}};
    static const make_rules none = {0};
    rules = (rules != NULL) ? rules : &none;
    pick_shape(m, contexts, rules, codes);
    if (rules->twins != NULL) {
        join_twins(rules->twins, codes);
    }
    const bool only_last = rules->suits_levels || rules->repeats_last;
    if (only_last && codes->copies && codes->count < MAKE_CODES &&
        memchr(codes->map, codes->map[codes->contexts], codes->contexts) != NULL) {
        codes->map[codes->contexts] = (uint8_t)codes->count++; /* a code of its own, which costs no bits then */
    }
    for (uint32_t i = 0; i < count; ++i) {
        find_copies(m, lists[i], only_last, codes->copies, codes->min_length);
    }
    pick_configs(m, lists, count, rules->suits_lanes ? (int32_t)rules->low_bits : -1, codes);
    make_put(m, w, codes->copies ? 1U : 0U, 1U);
    if (codes->copies) {
        make_put_u32(m, w, &first_field, codes->first_length);
        make_put_u32(m, w, &min_field, codes->min_length);
        CHECK(tit_put_uint_config(w, codes->length_config, 8U));
    }
    put_map(m, w, codes);
    make_put(m, w, codes->is_prefix ? 1U : 0U, 1U);
    if (!codes->is_prefix) {
        make_put(m, w, codes->log_alphabet - 5U, 2U);
    }
    for (uint32_t i = 0; i < codes->count; ++i) {
        CHECK(tit_put_uint_config(w, codes->codes[i].config,
                                  codes->is_prefix ? (uint32_t)TIT_PREFIX_MAX_BITS : codes->log_alphabet));
    }
    put_tables(m, w, lists, count, codes);
}

void make_put_stream(maker *m, tit_bits *w, const make_codes *codes, const make_numbers *list) {
    (void)m;
    make_token tokens[2];
    if (codes->is_prefix) {
        for (uint32_t k = 0; k < list->step_count; ++k) {
            const uint32_t used = tokens_of(codes, &list->steps[k], tokens);
            CHECK(tit_bits_reserve(w, 2U * TIT_BITS_SLACK));
            for (uint32_t t = 0; t < used; ++t) {
                const tit_prefix_code p = codes->codes[tokens[t].code].prefix[tokens[t].token.token];
                tit_put(w, p.bits, p.len);
                tit_put(w, tokens[t].token.extra, tokens[t].token.extra_bits);
            }
        }
        return;
    }
    tit_tail tail;
    CHECK(tit_tail_start(&tail, w, 64U));
    for (uint32_t k = list->step_count; k-- > 0U;) {
        CHECK(tit_tail_reserve(&tail, 4U));
        for (uint32_t t = tokens_of(codes, &list->steps[k], tokens); t-- > 0U;) {
            const tit_token v = tokens[t].token;
            uint32_t sent;
            tail.state = tit_ans_step(codes->codes[tokens[t].code].ans, v.token, tail.state, &sent);
            tit_tail_add(&tail, (uint64_t)v.extra << (sent >> 16U) | (sent & 0xFFFFU), v.extra_bits + (sent >> 16U));
            tit_tail_flush(&tail);
        }
    }
    CHECK(tit_tail_reserve(&tail, 4U));
    tit_tail_add_state(&tail);
    tit_tail_finish(&tail);
}

void make_put_numbers(maker *m, tit_bits *w, make_numbers *list, uint32_t contexts) {
    make_codes codes;
    make_put_codes(m, w, &list, 1U, contexts, NULL, &codes);
    make_put_stream(m, w, &codes, list);
}
