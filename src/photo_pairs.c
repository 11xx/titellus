#include "photo_pairs.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "cpu.h"
#include "forward.h"
#include "memory.h"
#include "photo_fixed_plan.h"
#include "photo_pairs_plan.h"
#include "photo_pairs_rows.h"

enum {
    CHANNELS = TIT_PAIR_CHANNELS,
    HEADER_BYTES = 32,
    PROBED_PIXELS = 1 << 16, /* enough to plan a picture of any size, */
    PROBED_SHARE = 16, /* and one in so many to plan a small one; one in 64 leads to wrong ways */
    PROBED_GROUPS = 32, /* at most, in which these pixels lie */
    SAMPLED_ROWS = 8, /* of a group, to choose its transform */
    RING = 3, /* rows of samples that are kept */
    WORD_BYTES = 3, /* that no word is longer than */

    /* The pairs of a group outside the order are found by a hash of twice as many places as there may be pairs. */
    HASH_BITS = 13,
    HASH_SIZE = 1 << HASH_BITS,
};

/* Pairs may take this much more room than the other way, and than expected before the other way is asked too. */
static const double WORTH = 1.025;
static const double DOUBT = 1.04;
static const double GROUP_ROOM = 2048.0; /* bits of a group that are not expected */

static_assert(HASH_SIZE >= 2 * TIT_PAIR_OTHERS, "the hash table is never more than half full");

/* The pairs that a group lists behind the order. */
typedef struct pair_list {
    int16_t first[TIT_PAIR_OTHERS];
    int16_t second[TIT_PAIR_OTHERS];
    uint32_t count;
    uint16_t places[HASH_SIZE]; /* one more than a place in the list, or 0 */
} pair_list;

/* What a thread needs for itself. */
typedef struct pairs_worker {
    int16_t *samples; /* RING rows for each channel, of TIT_FIXED_STRIDE */
    tit_pair_row row;
    pair_list others;
    tit_pair_counts counts;
    uint64_t probed; /* pixels */
    uint32_t most_far; /* pairs outside the order in a probed group, at most, as far as its rows tell */
    tit_fixed_row fixed_row; /* what the other way makes of the same rows */
    tit_fixed_counts fixed_counts[CHANNELS];
    uint8_t *room[2]; /* for the streams of the first channel and of pairs */
} pairs_worker;

typedef enum group_result {
    GROUP_DONE,
    GROUP_NO_ZEROS,
    GROUP_TOO_MANY, /* pairs for the list */
} group_result;

typedef struct pairs_job {
    const tit_pixels *pixels;
    tit_photo *photo;
    uint32_t group_dim;
    uint32_t columns;
    uint32_t count; /* of groups */
    uint32_t probes; /* groups that are probed, spread over the picture */
    uint32_t probe_rows; /* of each of them that is as high as the highest; lower ones have fewer */
    uint32_t highest;
    size_t room; /* bytes of each stream of a group, at most */
    bool plain;
    bool always; /* whatever the other way would make of it */
    uint8_t tokens[TIT_PAIRS]; /* of the order's pairs, by their places */
    uint32_t threads;
    pairs_worker **workers;
    tit_pair_plan *plan;
    double expected; /* bits of all groups, by the better one of both ways */
    _Atomic bool failed; /* memory ran out */
    _Atomic bool too_many; /* pairs in a group that the plan has no codes for */
} pairs_job;

static void close_worker(pairs_worker *w) {
    if (w != NULL) {
        tit_drop(w->samples);
        tit_drop(w->room[0]);
        tit_drop(w->room[1]);
        tit_drop(w);
    }
}

/* The memory of a worker, which it fetches itself with its first task. Null when there is none. */
static pairs_worker *open_worker(pairs_job *job, uint32_t worker) {
    if (job->workers[worker] != NULL) {
        return job->workers[worker];
    }
    pairs_worker *w = tit_new_zeroed(1U, sizeof *w);
    if (w != NULL) {
        w->samples = tit_new_zeroed((size_t)RING * TIT_PHOTO_CHANNELS * TIT_FIXED_STRIDE, sizeof *w->samples);
        w->room[0] = tit_new(job->room);
        w->room[1] = tit_new(job->room);
        if (w->samples == NULL || w->room[0] == NULL || w->room[1] == NULL) {
            close_worker(w);
            w = NULL;
        }
    }
    if (w == NULL) {
        atomic_store(&job->failed, true);
    }
    job->workers[worker] = w;
    return w;
}

static int16_t *sample_row(const pairs_worker *w, uint32_t channel, uint32_t y) {
    return w->samples + (size_t)(channel * RING + y % RING) * TIT_FIXED_STRIDE + TIT_PHOTO_PADDING;
}

/* Reads a row, and fills in what the format takes for pixels at its sides. */
static void load_row(pairs_worker *w, const tit_photo_group *g, uint32_t y, bool plain) {
    int16_t *rows[TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        rows[c] = sample_row(w, c, y);
    }
    tit_photo_load_row(g, y, rows, plain);
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        rows[c][g->width] = rows[c][g->width - 1U];
        rows[c][-1] = (y > 0U) ? sample_row(w, c, y - 1U)[0] : 0;
    }
}

/* A group with the transform that suits it, which is the same each time. */
static tit_photo_group open_group(const pairs_job *job, pairs_worker *w, uint32_t index) {
    tit_photo_group g = tit_photo_group_at(job->pixels, CHANNELS, job->group_dim, index);
    int16_t *rows[2][TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        rows[0][c] = sample_row(w, c, 0U);
        rows[1][c] = sample_row(w, c, 1U);
    }
    g.transform = tit_photo_choose_transform(&g, SAMPLED_ROWS, rows[0], rows[1], job->plain);
    return g;
}

/* Above the first row lie zeros, by which the gradient becomes the pixel to the left, as the format wants it. */
static void describe_row(pairs_worker *w, uint32_t width, uint32_t y, bool plain) {
    static const int16_t zeros[TIT_FIXED_STRIDE] = {0};
    tit_channel_rows rows[CHANNELS];
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        rows[c].at = sample_row(w, c, y);
        rows[c].up = zeros + TIT_PHOTO_PADDING;
        if (y > 0U) {
            int16_t *up = sample_row(w, c, y - 1U);
            up[-1] = up[0];
            rows[c].up = up;
        }
        rows[c].over = (y > 1U) ? sample_row(w, c, y - 2U) : rows[c].up;
    }
    tit_pair_describe(&w->row, rows, width, plain);
}

/* The place of a pair in the list of a group, which may be a new one. most when so many are there. */
static uint32_t find_other(pair_list *list, int16_t first, int16_t second, uint32_t most) {
    const uint32_t key = (uint32_t)(uint16_t)first << 16U | (uint16_t)second;
    uint32_t at = key * UINT32_C(0x9E3779B1) >> (32U - HASH_BITS);
    while (list->places[at] != 0U) {
        const uint32_t i = list->places[at] - 1U;
        if (list->first[i] == first && list->second[i] == second) {
            return i;
        }
        at = (at + 1U) % HASH_SIZE;
    }
    if (list->count < most) {
        list->first[list->count] = first;
        list->second[list->count] = second;
        list->places[at] = (uint16_t)(list->count + 1U);
        return list->count++;
    }
    return most;
}

/* Returns how many pairs lie outside the order. */
static uint32_t count_row(pairs_worker *w, const uint8_t *tokens, uint32_t width) {
    uint32_t far = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t number = w->row.chief[x] % TIT_PHOTO_NUMBERS;
        const uint32_t place = w->row.places[x];
        const bool is_far = place == TIT_PAIR_FAR;
        const uint32_t token = is_far ? (uint32_t)TIT_PAIR_CELLS : tokens[place % TIT_PAIRS];
        const uint32_t level = is_far ? tit_pair_level(w->row.chief[x]) : place >> TIT_PAIR_PLACE_BITS;
        w->counts.chief[w->row.chief[x] / TIT_PHOTO_NUMBERS][tit_tokenize(tit_chief_config, number).token] += 1U;
        w->counts.pairs[level][token] += 1U;
        far += is_far ? 1U : 0U;
    }
    return far;
}

/* Counts numbers in some rows of a group. */
static void probe_group(void *context, uint32_t worker, uint32_t index) {
    pairs_job *job = context;
    pairs_worker *w = open_worker(job, worker);
    if (w == NULL) {
        return;
    }
    const tit_photo_group g = open_group(job, w, tit_photo_sampled_group(index, job->probes, job->count));
    const uint32_t count = tit_photo_sampled_rows(job->probe_rows, g.height, job->highest);
    uint32_t far = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t y = tit_photo_sampled_row(index, i, count, g.height);
        for (uint32_t row = (y < RING) ? 0U : y - (RING - 1U); row <= y; ++row) {
            load_row(w, &g, row, job->plain);
        }
        describe_row(w, g.width, y, job->plain);
        far += count_row(w, job->tokens, g.width);
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            int16_t *up = sample_row(w, c, (y > 0U) ? y - 1U : 1U);
            tit_fixed_describe(&w->fixed_row, sample_row(w, c, y), up, y == 0U, g.width, job->plain);
            tit_fixed_count(w->fixed_counts[c], &w->fixed_row, g.width);
        }
    }
    w->probed += (uint64_t)count * g.width;
    w->most_far = (far * g.height / count > w->most_far) ? far * g.height / count : w->most_far;
}

/* Bits that the other way takes for the rows that were probed. */
static uint64_t fixed_cost(const tit_fixed_channel *plan, tit_fixed_counts counts) {
    uint64_t cost = 0;
    for (uint32_t k = 0; k < TIT_FIXED_LEVELS; ++k) {
        for (uint32_t t = 0; t < TIT_FIXED_SYMBOLS; ++t) {
            const uint32_t split = 1U << tit_fixed_config.split;
            const bool is_copy = t >= TIT_FIXED_NUMBER_TOKENS;
            const uint32_t beyond = is_copy ? t - TIT_FIXED_NUMBER_TOKENS : (t < split) ? 0U : t - split + 3U;
            const uint32_t raw = (is_copy && beyond > 0U) ? beyond - 1U : beyond;
            cost += (uint64_t)counts[k][t] * (plan->prefix[k][t].len + raw);
        }
    }
    return cost;
}

static uint64_t add_fixed_costs(const pairs_job *job, tit_code_scratch *scratch, tit_fixed_channel *plan) {
    uint64_t cost = 0;
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        tit_fixed_counts counts = {{0}};
        for (uint32_t i = 0; i < job->threads; ++i) {
            for (uint32_t k = 0; job->workers[i] != NULL && k < TIT_FIXED_LEVELS * TIT_FIXED_SYMBOLS; ++k) {
                counts[k / TIT_FIXED_SYMBOLS][k % TIT_FIXED_SYMBOLS] +=
                    job->workers[i]->fixed_counts[c][k / TIT_FIXED_SYMBOLS][k % TIT_FIXED_SYMBOLS];
            }
        }
        tit_fixed_make_codes(plan, counts, scratch);
        cost += fixed_cost(plan, counts);
    }
    return cost;
}

static void add_counts(const pairs_job *job, tit_pair_counts *counts) {
    for (uint32_t i = 0; i < job->threads; ++i) {
        for (uint32_t k = 0; job->workers[i] != NULL && k < TIT_PAIR_LEVELS; ++k) {
            for (uint32_t t = 0; t < TIT_CHIEF_TOKENS; ++t) {
                counts->chief[k][t] += job->workers[i]->counts.chief[k][t];
            }
            for (uint32_t t = 0; t < TIT_PAIR_TOKENS; ++t) {
                counts->pairs[k][t] += job->workers[i]->counts.pairs[k][t];
            }
        }
    }
}

/* What the probed rows say about all of them. */
static double cost_of_all(const pairs_job *job, uint64_t cost) {
    uint64_t probed = 0;
    for (uint32_t i = 0; i < job->threads; ++i) {
        probed += (job->workers[i] != NULL) ? job->workers[i]->probed : 0U;
    }
    return (double)cost * ((double)job->pixels->width * job->pixels->height / (double)probed);
}

/* Whether the other way takes so much less room that it is worth its slower reading. */
static tit_pairs_result judge_plan(pairs_job *job) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_fixed_channel *fixed = tit_new(sizeof *fixed);
    tit_pairs_result result = TIT_PAIRS_NO_MEMORY;
    if (scratch != NULL && fixed != NULL) {
        const tit_bits *rows = job->plan->order;
        const uint64_t order = (rows[0].len + rows[1].len) * 8U + rows[0].count + rows[1].count;
        const double other = cost_of_all(job, add_fixed_costs(job, scratch, fixed)) * WORTH;
        const double own = cost_of_all(job, job->plan->cost) + (double)order * job->count;
        job->expected = (own < other) ? own : other;
        result = (own > other) ? TIT_PAIRS_UNSUITED : TIT_PAIRS_DONE;
    }
    tit_drop(fixed);
    tit_drop(scratch);
    return result;
}

static uint64_t word_bits(uint32_t word) {
    return word & ((1U << TIT_WORD_SHIFT) - 1U);
}

static uint32_t word_count(uint32_t word) {
    return (word & ~TIT_WORD_RARE) >> TIT_WORD_SHIFT;
}

/* Writes a pair that has no code, by its place in the list. False when that is full. */
static bool put_other(const pairs_job *job, pairs_worker *w, tit_forward *f, uint32_t x) {
    const uint32_t most = job->plan->other_pairs;
    const uint32_t i = find_other(&w->others, w->row.errors[0][x], w->row.errors[1][x], most);
    if (i == most) {
        return false;
    }
    const uint32_t word = job->plan->others[tit_pair_level(w->row.chief[x])][i >> TIT_PAIR_OTHER_BITS];
    const uint64_t raw = i & ((1U << TIT_PAIR_OTHER_BITS) - 1U);
    tit_forward_put(f, word_bits(word) | raw << word_count(word), word_count(word) + TIT_PAIR_OTHER_BITS);
    return true;
}

static bool put_pair(const pairs_job *job, pairs_worker *w, tit_forward *f, uint32_t x) {
    const uint32_t word = job->plan->pairs[w->row.places[x]];
    if (word == TIT_WORD_RARE) {
        return put_other(job, w, f, x);
    }
    tit_forward_put(f, word_bits(word), word_count(word));
    return true;
}

enum { STEP = 3 }; /* numbers of a stream that are put at once */

/* Puts words of which none is rare. */
static inline __attribute__((always_inline)) void put_step(tit_forward *f, const uint32_t words[STEP]) {
    static_assert(STEP == 3 && STEP * (TIT_CHIEF_CODE_BITS + 9) <= 56, "a step is put at once");
    const uint32_t one = words[0] >> TIT_WORD_SHIFT;
    const uint32_t two = one + (words[1] >> TIT_WORD_SHIFT);
    tit_forward_put(f, word_bits(words[0]) | word_bits(words[1]) << one | word_bits(words[2]) << two,
                    two + (words[2] >> TIT_WORD_SHIFT));
}

/*
 * Puts steps of both streams by turns, since each step waits for the one before it in the same stream, until a word is
 * rare or less than a step is left. Returns the next number.
 */
static inline __attribute__((always_inline)) uint32_t put_steps(const tit_pair_plan *plan, const tit_pair_row *row,
                                                                tit_forward streams[2], uint32_t from, uint32_t to) {
    tit_forward first = streams[0]; /* copies that can stay in registers */
    tit_forward second = streams[1];
    uint32_t x = from;
    for (; x + STEP <= to; x += STEP) {
        const uint32_t a[STEP] = {plan->chief[row->chief[x]], plan->chief[row->chief[x + 1U]],
                                  plan->chief[row->chief[x + 2U]]};
        const uint32_t b[STEP] = {plan->pairs[row->places[x]], plan->pairs[row->places[x + 1U]],
                                  plan->pairs[row->places[x + 2U]]};
        if (((a[0] | a[1] | a[2] | b[0] | b[1] | b[2]) & TIT_WORD_RARE) != 0U) {
            break;
        }
        put_step(&first, a);
        put_step(&second, b);
    }
    streams[0] = first;
    streams[1] = second;
    return x;
}

static inline __attribute__((always_inline)) bool put_numbers(const pairs_job *job, pairs_worker *w,
                                                              tit_forward streams[2], uint32_t width) {
    const tit_pair_plan *plan = job->plan;
    for (uint32_t x = 0; x < width;) {
        x = put_steps(plan, &w->row, streams, x, width);
        for (const uint32_t end = (x + STEP < width) ? x + STEP : width; x < end; ++x) {
            const uint32_t word = plan->chief[w->row.chief[x]];
            tit_forward_put(&streams[0], word_bits(word), word_count(word));
            if (!put_pair(job, w, &streams[1], x)) {
                return false;
            }
        }
    }
    return true;
}

#if TIT_X86
/* Shifts by numbers in registers take fewer instructions here. */
TIT_AVX2 static bool put_row_avx2(const pairs_job *job, pairs_worker *w, tit_forward streams[2], uint32_t width) {
    return put_numbers(job, w, streams, width);
}
#endif

static bool put_row(const pairs_job *job, pairs_worker *w, tit_forward streams[2], uint32_t width) {
#if TIT_X86
    if (!job->plain) {
        return put_row_avx2(job, w, streams, width);
    }
#endif
    return put_numbers(job, w, streams, width);
}

/*
 * The start of a stream: the shared tree, usual weights and two transforms. Readers do not agree whether numbers to be
 * added to a guess count among the colours of a palette or come beside them, so there are as many colours, which
 * nothing uses and which take no bits. When the palette lists whole numbers, there are none to be added.
 */
static void put_stream_header(tit_bits *out, tit_transform transform, uint32_t pairs, bool is_whole) {
    static const tit_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    static const tit_u32 colours_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    static const tit_u32 deltas_field = {.offset = {0U, 1U, 257U, 1281U}, .bits = {0U, 8U, 10U, 16U}};
    tit_put(out, 3U, 2U);
    tit_put(out, 2U, 2U); /* transforms */
    tit_put(out, 0U, 4U);
    tit_put(out, 0U, 7U); /* a colour transform of the channels from 0 on */
    tit_put_u32(out, &transform_field, (uint32_t)transform);
    tit_put(out, 1U, 2U); /* a palette */
    tit_put(out, 1U << 2U, 5U); /* of the channels from 1 on */
    tit_put(out, 3U, 2U); /* so many less 1, in 13 bits */
    tit_put(out, 1U, 13U);
    tit_put_u32(out, &colours_field, pairs);
    tit_put_u32(out, &deltas_field, is_whole ? 0U : pairs);
    tit_put(out, TIT_PREDICT_GRADIENT, 4U);
}

/* The order, and behind each of its rows what this group has beside it, filled up to the same number in all groups. */
static bool put_palette(tit_bits *out, const tit_pair_plan *plan, const pair_list *others) {
    for (uint32_t k = 0; k < 2U; ++k) {
        const int16_t *values = (k == 0U) ? others->first : others->second;
        if (!tit_put_bits(out, &plan->order[k]) || !tit_bits_reserve(out, (size_t)others->count * 4U + HEADER_BYTES)) {
            return false;
        }
        int32_t last = TIT_PAIR_SIDE / 2 - 1; /* the last pair of the order is the largest one */
        for (uint32_t i = 0; i < others->count; ++i) {
            tit_pair_put_step(out, plan, k, values[i] - last);
            last = values[i];
        }
        tit_pair_put_rest(out, plan, k, plan->other_pairs - others->count);
    }
    return true;
}

/* Describes the numbers of a row themselves in place of what they are off a guess, all for the list of the group. */
static void describe_whole(pairs_worker *w, uint32_t width, uint32_t y) {
    for (uint32_t k = 0; k < 2U; ++k) {
        memcpy(w->row.errors[k], sample_row(w, k + 1U, y), width * sizeof *w->row.errors[k]);
    }
    for (uint32_t x = 0; x < width; ++x) {
        w->row.places[x] = TIT_PAIR_FAR;
    }
}

/* Fills both streams of a group. */
static group_result code_group(const pairs_job *job, pairs_worker *w, const tit_photo_group *g, tit_forward streams[2],
                               bool is_whole) {
    bool has_zeros = false;
    streams[0] = (tit_forward){.at = w->room[0]};
    streams[1] = (tit_forward){.at = w->room[1]};
    w->others.count = 0;
    memset(w->others.places, 0, sizeof w->others.places);
    for (uint32_t y = 0; y < g->height; ++y) {
        load_row(w, g, y, job->plain);
        describe_row(w, g->width, y, job->plain);
        if (is_whole) {
            describe_whole(w, g->width, y);
        }
        has_zeros = has_zeros || w->row.has_zeros;
        if (!put_row(job, w, streams, g->width)) {
            return GROUP_TOO_MANY;
        }
    }
    return (has_zeros || is_whole) ? GROUP_DONE : GROUP_NO_ZEROS;
}

/* A group without two zeros anywhere, which hardly happens but in small ones, lists whole numbers: see
 * photo_pairs_plan.c. */
static void write_group(pairs_job *job, pairs_worker *w, uint32_t index) {
    const tit_photo_group g = open_group(job, w, index);
    tit_forward streams[2];
    group_result result = code_group(job, w, &g, streams, false);
    const bool is_whole = result == GROUP_NO_ZEROS;
    if (is_whole) {
        result = code_group(job, w, &g, streams, true);
    }
    if (result == GROUP_TOO_MANY) {
        atomic_store(&job->too_many, true);
        return;
    }
    tit_bits *out = &job->photo->group_bits[index];
    bool ok = tit_bits_reserve(out, HEADER_BYTES);
    if (ok) {
        put_stream_header(out, g.transform, TIT_PAIRS + job->plan->other_pairs, is_whole);
        ok = put_palette(out, job->plan, &w->others);
    }
    const size_t bytes = (size_t)(streams[0].at - w->room[0]) + (size_t)(streams[1].at - w->room[1]);
    if (!ok || !tit_bits_reserve(out, bytes + HEADER_BYTES)) {
        atomic_store(&job->failed, true);
        return;
    }
    tit_forward_append(out, w->room[0], &streams[0]);
    tit_forward_append(out, w->room[1], &streams[1]);
    tit_align(out);
}

/* The tree and the codes, and in a picture of several groups the header of an empty stream behind them. */
static bool put_shared(const pairs_job *job, tit_bits *out) {
    if (!tit_bits_reserve(out, HEADER_BYTES)) {
        return false;
    }
    tit_put(out, 1U, 1U); /* default quantisation */
    tit_put(out, 1U, 1U); /* a shared tree */
    if (!tit_put_bits(out, &job->plan->tables) || !tit_bits_reserve(out, HEADER_BYTES)) {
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
    pairs_job *job = context;
    pairs_worker *w = open_worker(job, worker);
    if (w == NULL || atomic_load_explicit(&job->too_many, memory_order_relaxed)) {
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

/* Whether some group is likely to list more pairs than the smaller plan has codes for. */
static bool has_many_far(const pairs_job *job) {
    enum { MANY = 1024 };
    uint32_t most = 0;
    for (uint32_t i = 0; i < job->threads; ++i) {
        most = (job->workers[i] != NULL && job->workers[i]->most_far > most) ? job->workers[i]->most_far : most;
    }
    return most > MANY;
}

static void clear(tit_bits *bits) {
    *bits = (tit_bits){.data = bits->data, .capacity = bits->capacity};
}

/* Writes all sections with a plan. */
static tit_pairs_result write_sections(pairs_job *job, tit_pool *pool) {
    clear(&job->photo->shared_bits);
    for (uint32_t i = 0; i < job->count; ++i) {
        clear(&job->photo->group_bits[i]);
    }
    atomic_store(&job->too_many, false);
    tit_pool_run(pool, (job->count > 1U) ? job->count + 1U : 1U, write_part, job);
    return atomic_load(&job->failed) ? TIT_PAIRS_NO_MEMORY
                                     : (atomic_load(&job->too_many) ? TIT_PAIRS_UNSUITED : TIT_PAIRS_DONE);
}

/* The probed rows may have been unlike the others, or groups may have had to list whole numbers. */
static bool is_large(const pairs_job *job) {
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < job->count; ++i) {
        bytes += job->photo->group_bits[i].len;
    }
    return (double)bytes * 8.0 > job->expected * DOUBT + (double)job->count * GROUP_ROOM;
}

/* Writes all sections, a second time when a group has more pairs than the smaller plan has codes for. */
static tit_pairs_result plan_and_write(pairs_job *job, tit_pool *pool, const tit_pair_counts *counts) {
    const bool has_many = has_many_far(job);
    job->plan = tit_pair_plan_open(counts, has_many);
    tit_pairs_result result = (job->plan == NULL) ? TIT_PAIRS_NO_MEMORY
                              : job->always       ? TIT_PAIRS_DONE
                                                  : judge_plan(job);
    if (result != TIT_PAIRS_DONE) {
        return result;
    }
    result = write_sections(job, pool);
    if (result == TIT_PAIRS_UNSUITED && !has_many) {
        tit_pair_plan_close(job->plan);
        job->plan = tit_pair_plan_open(counts, true);
        result = (job->plan == NULL) ? TIT_PAIRS_NO_MEMORY : write_sections(job, pool);
    }
    return (result == TIT_PAIRS_DONE && !job->always && is_large(job)) ? TIT_PAIRS_DOUBTFUL : result;
}

static tit_pairs_result run_job(pairs_job *job, tit_pool *pool) {
    tit_photo *photo = job->photo;
    job->workers = tit_new_zeroed(job->threads, sizeof(pairs_worker *));
    photo->groups = tit_new_zeroed(job->count, sizeof *photo->groups);
    photo->group_bits = tit_new_zeroed(job->count, sizeof *photo->group_bits);
    if (job->workers == NULL || photo->groups == NULL || photo->group_bits == NULL) {
        return TIT_PAIRS_NO_MEMORY;
    }
    int16_t order[2][TIT_PAIRS];
    tit_pair_list(order[0], order[1]);
    for (uint32_t i = 0; i < TIT_PAIRS; ++i) {
        job->tokens[tit_pair_place(order[0][i], order[1][i])] = (uint8_t)tit_tokenize(tit_pair_config, i).token;
    }
    tit_pool_run(pool, job->probes, probe_group, job);
    if (atomic_load(&job->failed)) {
        return TIT_PAIRS_NO_MEMORY;
    }
    tit_pair_counts counts = {0};
    add_counts(job, &counts);
    const tit_pairs_result result = plan_and_write(job, pool, &counts);
    photo->shared = (tit_section){.data = photo->shared_bits.data, .size = photo->shared_bits.len};
    for (uint32_t i = 0; i < job->count; ++i) {
        photo->groups[i] = (tit_section){.data = photo->group_bits[i].data, .size = photo->group_bits[i].len};
    }
    return result;
}

tit_pairs_result tit_photo_code_pairs(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                      bool plain, bool always) {
    assert(!pixels->has_alpha);
    const uint32_t columns = (pixels->width + group_dim - 1U) / group_dim;
    const uint32_t rows = (pixels->height + group_dim - 1U) / group_dim;
    const uint32_t widest = (pixels->width < group_dim) ? pixels->width : group_dim;
    const uint32_t highest = (pixels->height < group_dim) ? pixels->height : group_dim;
    const uint32_t probes = (columns * rows < PROBED_GROUPS) ? columns * rows : PROBED_GROUPS;
    const uint64_t share = (uint64_t)pixels->width * pixels->height / PROBED_SHARE;
    const uint32_t probe_rows = (uint32_t)((share < PROBED_PIXELS) ? share : PROBED_PIXELS) / (probes * widest);
    tit_photo made = {.group_count = columns * rows};
    pairs_job job = {
        .pixels = pixels,
        .photo = &made,
        .group_dim = group_dim,
        .columns = columns,
        .count = columns * rows,
        .probes = probes,
        .probe_rows = (probe_rows == 0U) ? 1U : probe_rows,
        .highest = highest,
        .room = (size_t)widest * highest * WORD_BYTES + HEADER_BYTES,
        .plain = plain,
        .always = always,
        .threads = tit_pool_threads(pool),
    };
    const tit_pairs_result result = run_job(&job, pool);
    for (uint32_t i = 0; job.workers != NULL && i < job.threads; ++i) {
        close_worker(job.workers[i]);
    }
    tit_drop(job.workers);
    tit_pair_plan_close(job.plan);
    if (result != TIT_PAIRS_DONE && result != TIT_PAIRS_DOUBTFUL) {
        tit_photo_release(&made);
        return result;
    }
    *photo = made;
    return result;
}
