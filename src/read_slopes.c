#include "read_slopes.h"

#include "read_streams.h"

#if TIT_VECTORS

enum {
    LANES = TIT_LANES,
    CHANNELS = 4,
    INNER = 8, /* levels at most, as many as a vector has places */
    OUTER = 3,
    ROWS = 3, /* that a guess needs */
    BEFORE = 2, /* columns in front of a row */
    BEHIND = 3,
    RAW_FIELD = 5, /* bits of a slot that hold the number of raw bits */
    MOST_NUMBER_BITS = 20, /* so that sums of samples stay within 32 bits */
    LARGEST = 1 << MOST_NUMBER_BITS,
    STEEPEST = 2 * LARGEST, /* what lies between two samples */
    CANCEL_ROWS = 32,
};

/* What the cells of a channel are read with. Levels of the inner slope are places in a vector. */
typedef struct slope_channel {
    int32_t inner[INNER - 1]; /* a slope is on the level that says how many of these it is steeper than */
    int32_t outer[OUTER - 1];
    uint32_t inner_count;
    uint32_t outer_count;
    int32_t slots[OUTER][INNER]; /* where those of the code begin */
    int32_t means[OUTER][INNER]; /* all bits set where the guess is the mean of all neighbours */
} slope_channel;

struct tit_slope_lanes {
    uint32_t channels;
    uint32_t log_alphabet;
    tit_lane_slot *slots;
    slope_channel of[CHANNELS];
};

/* Notes a size at which answers change, in order. False when there are too many, or no slope is that steep. */
static bool note_limit(int32_t *limits, uint32_t *count, uint32_t most, int32_t value) {
    const int32_t size = (value >= 0) ? value : -1 - value;
    uint32_t at = 0;
    while (at < *count && limits[at] < size) {
        at += 1U;
    }
    if (at < *count && limits[at] == size) {
        return true;
    }
    if (*count == most || size >= STEEPEST) {
        return false;
    }
    memmove(limits + at + 1U, limits + at, (*count - at) * sizeof *limits);
    limits[at] = size;
    *count += 1U;
    return true;
}

static bool find_limits(const tit_read_tree *tree, slope_channel *c) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            const bool is_known =
                n->predictor == (uint8_t)TIT_PREDICT_GRADIENT || n->predictor == (uint8_t)TIT_PREDICT_WIDE;
            if (!is_known || n->value != 0 || n->multiplier != 1U) {
                return false;
            }
        } else if (n->property == TIT_RIGHT_SLOPE) {
            if (!note_limit(c->outer, &c->outer_count, OUTER - 1, n->value)) {
                return false;
            }
        } else if (!note_limit(c->inner, &c->inner_count, INNER - 1, n->value)) {
            return false;
        }
    }
    return true;
}

/* A slope on a level, which has the sign of the level. */
static int32_t slope_on(const int32_t *limits, int32_t level) {
    return (level == 0) ? 0 : (level > 0) ? limits[level - 1] + 1 : -limits[-level - 1] - 1;
}

static uint32_t size_of(int32_t level) {
    return (uint32_t)((level < 0) ? -level : level);
}

/* Finds the leaf of each cell. False when slopes on the same levels lead to different ones. */
static bool fill_cells(const tit_read_tree *tree, uint32_t log_alphabet, slope_channel *c) {
    const int32_t inner = (int32_t)c->inner_count;
    const int32_t outer = (int32_t)c->outer_count;
    int32_t properties[TIT_RIGHT_SLOPE + 1] = {0};
    memset(c->slots, 0xFF, sizeof c->slots);
    for (int32_t left = -inner; left <= inner; ++left) {
        properties[TIT_LEFT_SLOPE] = slope_on(c->inner, left);
        for (int32_t up = -inner; up <= inner; ++up) {
            properties[TIT_UP_SLOPE] = slope_on(c->inner, up);
            const uint32_t steepest = (size_of(left) > size_of(up)) ? size_of(left) : size_of(up);
            for (int32_t right = -outer; right <= outer; ++right) {
                properties[TIT_RIGHT_SLOPE] = slope_on(c->outer, right);
                const tit_read_node *leaf = tit_tree_walk(tree->nodes, properties);
                const int32_t slots = (int32_t)(leaf->next << log_alphabet);
                const int32_t mean = (leaf->predictor == (uint8_t)TIT_PREDICT_WIDE) ? -1 : 0;
                int32_t *cell = &c->slots[size_of(right)][steepest];
                int32_t *cell_mean = &c->means[size_of(right)][steepest];
                if (*cell >= 0 && (*cell != slots || *cell_mean != mean)) {
                    return false;
                }
                *cell = slots;
                *cell_mean = mean;
            }
        }
    }
    return true;
}

/* A symbol: its frequency less one, the number of raw bits, and what stands above these in the number. */
static bool pack_symbol(tit_uint_config config, uint32_t token, uint32_t freq, uint32_t *packed) {
    const uint32_t split = 1U << config.split;
    uint32_t raw = 0;
    uint32_t top = token;
    if (token >= split) {
        raw = config.split - config.msb + ((token - split) >> config.msb);
        top = 1U << config.msb | ((token - split) & ((1U << config.msb) - 1U));
    }
    if (freq == 0U || raw >= MOST_NUMBER_BITS || (uint64_t)top << raw >= LARGEST) {
        return false;
    }
    *packed = (freq - 1U) | raw << TIT_LANE_FREQ_BITS | top << (TIT_LANE_FREQ_BITS + RAW_FIELD);
    return true;
}

static bool pack_codes(const tit_codes *codes, tit_lane_slot *slots) {
    static_assert(1U << (32 - TIT_LANE_FREQ_BITS - RAW_FIELD) > 1U << 14U, "what stands above raw bits fits");
    const uint32_t alphabet = 1U << codes->log_alphabet;
    for (uint32_t i = 0; i < codes->count * alphabet; ++i) {
        const tit_uint_config config = codes->configs[i / alphabet];
        const tit_ans_slot from = codes->slots[i];
        tit_lane_slot *to = &slots[i];
        to->own_size = from.own;
        to->other_first = from.other_first;
        if (config.lsb != 0U || config.msb > 13U ||
            (from.own > 0U && !pack_symbol(config, i % alphabet, from.own_freq, &to->own)) ||
            (from.own < TIT_ANS_SCALE / alphabet && !pack_symbol(config, from.other, from.other_freq, &to->other))) {
            return false;
        }
    }
    return true;
}

/* Whether groups hold all planes of the picture, in codes of the frame, by slopes. */
static bool is_shape_known(const tit_frame_context *c, const tit_read_frame *frame) {
    const uint32_t planes = tit_plane_count(&c->kinds);
    const uint32_t known =
        1U << TIT_CHANNEL | 1U << TIT_STREAM | 1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE;
    if (!frame->local || frame->coding == NULL || planes > CHANNELS || frame->shared.count != frame->here + planes) {
        return false;
    }
    const tit_coding *coding = frame->coding;
    return !coding->codes.prefix && !coding->codes.copies && (coding->tree.asked & ~known) == 0U &&
           coding->tree.earlier == 0U;
}

titellus_status tit_slope_lanes_open(const tit_frame_context *c, const tit_read_frame *frame, tit_slope_lanes **plan) {
    *plan = NULL;
    if (!tit_cpu_has_vectors() || !is_shape_known(c, frame)) {
        return TITELLUS_OK;
    }
    const tit_coding *coding = frame->coding;
    const size_t slots = (size_t)coding->codes.count << coding->codes.log_alphabet;
    tit_slope_lanes *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    tit_read_tree pruned = {.nodes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *pruned.nodes)};
    bool fits = p != NULL && pruned.nodes != NULL;
    if (fits) {
        p->channels = tit_plane_count(&c->kinds);
        p->log_alphabet = coding->codes.log_alphabet;
        p->slots = tit_guard_calloc(c->guard, slots, sizeof *p->slots);
        fits = p->slots != NULL && tit_guard_spend(c->guard, slots) && pack_codes(&coding->codes, p->slots);
    }
    for (uint32_t i = 0; fits && i < p->channels; ++i) {
        /* Trees may tell groups apart, but only from the stream that all share. */
        tit_tree_prune(&coding->tree, i, UINT16_MAX, &pruned);
        fits = tit_guard_spend(c->guard, pruned.count) && find_limits(&pruned, &p->of[i]) &&
               fill_cells(&pruned, p->log_alphabet, &p->of[i]);
    }
    tit_guard_free(c->guard, pruned.nodes);
    if (!fits) {
        tit_slope_lanes_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    *plan = p;
    return TITELLUS_OK;
}

void tit_slope_lanes_close(tit_guard *guard, tit_slope_lanes *plan) {
    if (plan != NULL) {
        tit_guard_free(guard, plan->slots);
        tit_guard_free(guard, plan);
    }
}

typedef struct reader {
    tit_lane_source source;
    tit_lane_state at; /* outside is not zero after a sample was too large */
    int32_t *rows[ROWS]; /* that take turns: for each column one sample of every lane */
    uint32_t widths[LANES]; /* 0 for a lane without a group */
    uint32_t heights[LANES];
    uint32_t width; /* of the widest one */
    uint32_t height;
} reader;

/* A channel in vectors. */
typedef struct channel_vectors {
    __m256i inner[INNER - 1];
    __m256i outer[OUTER - 1];
    __m256i slots[OUTER];
    __m256i means[OUTER];
} channel_vectors;

TIT_LANE_INLINE __m256i load(const int32_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

TIT_LANE_INLINE void store(int32_t *to, __m256i v) {
    _mm256_storeu_si256((__m256i *)(void *)to, v);
}

TIT_AVX2 static channel_vectors open_channel(const slope_channel *c) {
    channel_vectors v;
    for (uint32_t i = 0; i < INNER - 1; ++i) {
        v.inner[i] = _mm256_set1_epi32((i < c->inner_count) ? c->inner[i] : INT32_MAX);
    }
    for (uint32_t i = 0; i < OUTER - 1; ++i) {
        v.outer[i] = _mm256_set1_epi32((i < c->outer_count) ? c->outer[i] : INT32_MAX);
    }
    for (uint32_t i = 0; i < OUTER; ++i) {
        v.slots[i] = load(c->slots[i]);
        v.means[i] = load(c->means[i]);
    }
    return v;
}

/* The next number of each lane. */
TIT_LANE_INLINE __m256i next_numbers(const tit_lane_source *s, tit_lane_state *at, __m256i slots) {
    __m256i slot[4];
    __m256i raw;
    __m256i rest;
    tit_find_slots(s, at, slots, slot);
    const __m256i top = tit_take_parts(s, at, slot, RAW_FIELD, &raw, &rest);
    return _mm256_or_si256(_mm256_sllv_epi32(top, raw), rest);
}

TIT_LANE_INLINE __m256i add_number(__m256i guess, __m256i numbers) {
    const __m256i sign = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_and_si256(numbers, _mm256_set1_epi32(1)));
    return _mm256_add_epi32(guess, _mm256_xor_si256(_mm256_srli_epi32(numbers, 1), sign));
}

/* Notes samples that are too large for what comes after them, but not those of lanes that have none here. */
TIT_LANE_INLINE void check_samples(tit_lane_state *at, __m256i samples) {
    const __m256i moved = _mm256_add_epi32(samples, _mm256_set1_epi32(LARGEST));
    at->outside = _mm256_or_si256(at->outside, _mm256_srli_epi32(moved, MOST_NUMBER_BITS + 1));
}

/* A sixteenth, rounded towards 0. */
TIT_LANE_INLINE __m256i divide(__m256i sum) {
    const __m256i below = _mm256_srli_epi32(_mm256_srai_epi32(sum, 31), 28);
    return _mm256_srai_epi32(_mm256_add_epi32(sum, below), 4);
}

/* The samples around the next one. */
typedef struct near_lanes {
    __m256i left;
    __m256i left_left;
    __m256i up;
    __m256i up_left;
    __m256i up_right;
} near_lanes;

/* Reads a sample of each lane below the first row, and stores it at. */
TIT_LANE_INLINE void read_column(const tit_lane_source *s, tit_lane_state *at, const channel_vectors *c,
                                 near_lanes *near, const int32_t *up, const int32_t *up_up, int32_t *here) {
    const __m256i right_right = load(up + 2 * LANES);
    const __m256i w = near->left;
    const __m256i n = near->up;
    const __m256i ne = near->up_right;
    const __m256i down = _mm256_sub_epi32(near->up_left, n);
    const __m256i across = _mm256_abs_epi32(_mm256_sub_epi32(w, near->up_left));
    const __m256i inner = _mm256_max_epi32(across, _mm256_abs_epi32(down));
    const __m256i outer = _mm256_abs_epi32(_mm256_sub_epi32(n, ne));
    __m256i level = _mm256_setzero_si256();
#pragma GCC unroll 8
    for (uint32_t i = 0; i < INNER - 1; ++i) {
        level = _mm256_sub_epi32(level, _mm256_cmpgt_epi32(inner, c->inner[i]));
    }
    const __m256i is_steep = _mm256_cmpgt_epi32(outer, c->outer[0]);
    const __m256i is_steepest = _mm256_cmpgt_epi32(outer, c->outer[1]);
    __m256i slots = _mm256_permutevar8x32_epi32(c->slots[0], level);
    slots = _mm256_blendv_epi8(slots, _mm256_permutevar8x32_epi32(c->slots[1], level), is_steep);
    slots = _mm256_blendv_epi8(slots, _mm256_permutevar8x32_epi32(c->slots[2], level), is_steepest);
    __m256i means = _mm256_permutevar8x32_epi32(c->means[0], level);
    means = _mm256_blendv_epi8(means, _mm256_permutevar8x32_epi32(c->means[1], level), is_steep);
    means = _mm256_blendv_epi8(means, _mm256_permutevar8x32_epi32(c->means[2], level), is_steepest);
    const __m256i numbers = next_numbers(s, at, slots);

    const __m256i sloped = _mm256_sub_epi32(w, down);
    const __m256i gradient = _mm256_max_epi32(_mm256_min_epi32(sloped, _mm256_max_epi32(w, n)), _mm256_min_epi32(w, n));
    /* 6 n - 2 nn + 7 w + ww + nee + 3 ne + 8 */
    const __m256i thrice = _mm256_add_epi32(_mm256_slli_epi32(n, 1), n);
    const __m256i ups = _mm256_slli_epi32(_mm256_sub_epi32(thrice, load(up_up)), 1);
    const __m256i sides = _mm256_add_epi32(_mm256_sub_epi32(_mm256_slli_epi32(w, 3), w), near->left_left);
    const __m256i rights = _mm256_add_epi32(_mm256_add_epi32(_mm256_slli_epi32(ne, 1), ne), right_right);
    const __m256i sum = _mm256_add_epi32(_mm256_add_epi32(ups, rights), _mm256_add_epi32(sides, _mm256_set1_epi32(8)));
    const __m256i mean = divide(sum);
    const __m256i guess = _mm256_blendv_epi8(gradient, mean, means);
    const __m256i samples = add_number(guess, numbers);
    store(here, samples);
    check_samples(at, samples);
    *near = (near_lanes){.left = samples, .left_left = w, .up = ne, .up_left = n, .up_right = right_right};
}

/* The same in the first row, where a sample to the left stands for those above. */
TIT_LANE_INLINE void read_first(const tit_lane_source *s, tit_lane_state *at, const channel_vectors *c,
                                near_lanes *near, int32_t *here) {
    const __m256i flat = _mm256_setzero_si256(); /* the level */
    const __m256i w = near->left;
    const __m256i numbers = next_numbers(s, at, _mm256_permutevar8x32_epi32(c->slots[0], flat));
    const __m256i sum = _mm256_add_epi32(_mm256_sub_epi32(_mm256_slli_epi32(w, 4), w), near->left_left);
    const __m256i mean = divide(_mm256_add_epi32(sum, _mm256_set1_epi32(8)));
    const __m256i samples =
        add_number(_mm256_blendv_epi8(w, mean, _mm256_permutevar8x32_epi32(c->means[0], flat)), numbers);
    store(here, samples);
    check_samples(at, samples);
    near->left = samples;
    near->left_left = w;
}

/* Reads row y, of which each lane has so many columns. */
TIT_AVX2 static void read_row(reader *r, const channel_vectors *c, uint32_t y, const uint32_t widths[LANES],
                              uint32_t narrowest) {
    int32_t *here = r->rows[y % ROWS] + BEFORE * LANES;
    const int32_t *up = r->rows[(y + ROWS - 1U) % ROWS] + BEFORE * LANES;
    const int32_t *up_up = (y > 1U) ? r->rows[(y + ROWS - 2U) % ROWS] + BEFORE * LANES : up;
    const __m256i ends = load((const int32_t *)(const void *)widths);
    const tit_lane_source source = r->source; /* these stay in registers */
    tit_lane_state at = r->at;
    near_lanes near = {0};
    near.left = near.left_left = near.up = near.up_left = _mm256_setzero_si256();
    if (y > 0U) {
        near.left = near.left_left = near.up = near.up_left = load(up);
        near.up_right = load(up + LANES);
    }
    for (uint32_t x = 0; x < r->width; ++x) {
        const tit_lane_state before = at;
        int32_t *to = here + (size_t)x * LANES;
        if (y == 0U) {
            read_first(&source, &at, c, &near, to);
        } else {
            read_column(&source, &at, c, &near, up + (size_t)x * LANES, up_up + (size_t)x * LANES, to);
        }
        near.left_left = (x == 0U) ? near.left : near.left_left; /* the next one has one sample to its left */
        if (x >= narrowest) {
            const __m256i goes_on = _mm256_cmpgt_epi32(ends, _mm256_set1_epi32((int32_t)x));
            tit_lane_state kept = before;
            tit_keep_lanes(&kept, &at, goes_on);
            at = kept;
        }
    }
    r->at = at;
    /* What stands behind a row is as its last sample. */
    for (uint32_t lane = 0; lane < LANES; ++lane) {
        for (uint32_t i = 0; widths[lane] > 0U && i < BEHIND - 1; ++i) {
            const size_t last = (size_t)(widths[lane] - 1U) * LANES + lane;
            here[last + (size_t)(i + 1U) * LANES] = here[last];
        }
    }
}

/* Turns eight columns of eight lanes into eight samples of each lane. */
TIT_LANE_INLINE void turn_block(const int32_t *from, int32_t *const to[LANES], uint32_t x) {
    __m256i a[LANES];
    __m256i b[LANES];
#pragma GCC unroll 4
    for (uint32_t i = 0; i < LANES; i += 2U) {
        const __m256i v0 = load(from + (size_t)i * LANES);
        const __m256i v1 = load(from + (size_t)(i + 1U) * LANES);
        a[i] = _mm256_unpacklo_epi32(v0, v1);
        a[i + 1U] = _mm256_unpackhi_epi32(v0, v1);
    }
#pragma GCC unroll 2
    for (uint32_t i = 0; i < LANES; i += 4U) {
        b[i] = _mm256_unpacklo_epi64(a[i], a[i + 2U]);
        b[i + 1U] = _mm256_unpackhi_epi64(a[i], a[i + 2U]);
        b[i + 2U] = _mm256_unpacklo_epi64(a[i + 1U], a[i + 3U]);
        b[i + 3U] = _mm256_unpackhi_epi64(a[i + 1U], a[i + 3U]);
    }
#pragma GCC unroll 4
    for (uint32_t i = 0; i < LANES / 2; ++i) {
        store(to[i] + x, _mm256_permute2x128_si256(b[i], b[i + 4U], 0x20));
        store(to[i + 4U] + x, _mm256_permute2x128_si256(b[i], b[i + 4U], 0x31));
    }
}

/* Gives each lane its samples of a row. Whole blocks go to all lanes when they have room for them. */
TIT_AVX2 static void hand_out(const int32_t *from, int32_t *const to[LANES], const uint32_t widths[LANES],
                              uint32_t narrowest) {
    uint32_t x = 0;
    for (; x + LANES <= narrowest; x += LANES) {
        turn_block(from + (size_t)x * LANES, to, x);
    }
    for (uint32_t lane = 0; lane < LANES; ++lane) {
        for (uint32_t i = x; i < widths[lane]; ++i) {
            to[lane][i] = from[(size_t)i * LANES + lane];
        }
    }
}

static titellus_status read_channels(tit_guard *guard, const tit_slope_lanes *plan, reader *r, tit_modular *samples,
                                     const bool *done) {
    for (uint32_t c = 0; c < plan->channels; ++c) {
        const channel_vectors v = open_channel(&plan->of[c]);
        for (uint32_t y = 0; y < r->height; ++y) {
            uint32_t widths[LANES];
            int32_t *to[LANES] = {NULL};
            uint32_t narrowest = r->width;
            for (uint32_t i = 0; i < LANES; ++i) {
                widths[i] = (y < r->heights[i]) ? r->widths[i] : 0U;
                narrowest = (widths[i] < narrowest) ? widths[i] : narrowest;
                if (done[i]) {
                    const tit_plane *p = &samples[i].planes[c];
                    to[i] = p->data + (size_t)y * p->stride;
                }
            }
            if (y % CANCEL_ROWS == 0U && !tit_guard_spend(guard, (uint64_t)r->width * CANCEL_ROWS)) {
                return tit_guard_status(guard);
            }
            read_row(r, &v, y, widths, narrowest);
            hand_out(r->rows[y % ROWS] + BEFORE * LANES, to, widths, narrowest);
        }
    }
    return TITELLUS_OK;
}

/* Reads the front of a group and makes room for its samples. False when it does not have the shape that is known. */
static bool open_group(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group, tit_modular *samples,
                       tit_lane_stream *stream) {
    tit_group_stream g;
    const titellus_status status = tit_frame_open_group(c, frame, group, &g);
    *samples = g.part;
    const tit_area a = tit_area_of_group(&frame->header, group);
    bool fits = status == TITELLUS_OK && g.part.meta == 0U && g.part.shares_coding &&
                g.part.count == tit_plane_count(&c->kinds);
    for (uint32_t i = 0; fits && i < g.part.count; ++i) {
        const tit_plane *p = &g.part.planes[i];
        fits = p->width == a.width && p->height == a.height;
    }
    for (uint32_t i = 0; fits && i < g.part.count; ++i) {
        fits = tit_plane_reserve(c->guard, &samples->planes[i], false) == TITELLUS_OK;
    }
    return fits && tit_lane_stream_from(&g.in, tit_in_read(&g.in, 32U), g.start, g.size, stream);
}

static void check_lanes(const reader *r, bool *done) {
    uint32_t places[LANES];
    uint32_t outside[LANES];
    uint32_t states[LANES];
    memcpy(places, &r->at.places, sizeof places);
    memcpy(outside, &r->at.outside, sizeof outside);
    memcpy(states, &r->at.states, sizeof states);
    for (uint32_t i = 0; i < LANES; ++i) {
        done[i] = done[i] && places[i] <= r->source.ends[i] && outside[i] == 0U && states[i] == TIT_ANS_INITIAL;
    }
}

titellus_status tit_slope_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const uint32_t *groups,
                                     uint32_t count, tit_modular *samples, bool *done) {
    const tit_slope_lanes *plan = frame->slopes;
    tit_lane_stream streams[LANES] = {{0}};
    bool is_open[LANES] = {false};
    reader r;
    memset(&r, 0, sizeof r);
    for (uint32_t i = 0; i < count; ++i) {
        is_open[i] = open_group(c, frame, groups[i], &samples[i], &streams[i]);
        if (is_open[i]) {
            r.widths[i] = samples[i].planes[0].width;
            r.heights[i] = samples[i].planes[0].height;
            r.width = (r.widths[i] > r.width) ? r.widths[i] : r.width;
            r.height = (r.heights[i] > r.height) ? r.heights[i] : r.height;
        }
    }
    r.source.slots = plan->slots;
    r.source.log_alphabet = plan->log_alphabet;
    const size_t row = (size_t)(BEFORE + r.width + BEHIND) * LANES;
    r.rows[0] = tit_guard_calloc(c->guard, ROWS * row, sizeof *r.rows[0]);
    titellus_status status = tit_guard_status(c->guard);
    if (r.rows[0] != NULL && status == TITELLUS_OK) {
        r.rows[1] = r.rows[0] + row;
        r.rows[2] = r.rows[1] + row;
        if (tit_lane_streams_join(c->guard, streams, &r.source, &r.at)) {
            status = read_channels(c->guard, plan, &r, samples, is_open);
        } else {
            memset(is_open, 0, sizeof is_open);
            status = tit_guard_status(c->guard);
        }
        check_lanes(&r, is_open);
        tit_guard_free(c->guard, r.source.data);
    }
    tit_guard_free(c->guard, r.rows[0]);
    for (uint32_t i = 0; i < count; ++i) {
        done[i] = is_open[i];
        if (done[i] && status == TITELLUS_OK) {
            status = tit_frame_finish_group(c, frame, &samples[i]);
        }
    }
    return status;
}

#else

titellus_status tit_slope_lanes_open(const tit_frame_context *c, const tit_read_frame *frame, tit_slope_lanes **plan) {
    (void)c;
    (void)frame;
    *plan = NULL;
    return TITELLUS_OK;
}

void tit_slope_lanes_close(tit_guard *guard, tit_slope_lanes *plan) {
    (void)guard;
    (void)plan;
}

/* Without a plan, this is not called. */
titellus_status tit_slope_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const uint32_t *groups,
                                     uint32_t count, tit_modular *samples, bool *done) {
    (void)c;
    (void)frame;
    (void)groups;
    for (uint32_t i = 0; i < count; ++i) {
        samples[i] = (tit_modular){0};
        done[i] = false;
    }
    return TITELLUS_OK;
}

#endif
