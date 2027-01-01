#include "photo_plan.h"

#include <stdlib.h>

#include "cpu.h"
#include "memory.h"

/*
 * The cells of a channel are a box of error, before and slope levels. The box is cut along the levels of errors,
 * each part along the levels of the channel before, and each of those from the steepest slopes down.
 */
enum {
    ROUNDS = 3, /* of moving regions to better codes */
    WIDTH = 8, /* of the vectors, however the processor makes them up; sums depend on it */
    MAX_DEPTH = 5, /* of cuts by halves through the levels of errors */
    MOST_STEEP_CUTS = 6, /* by four slopes, one below the other: a tree may be 64 questions deep */
    SPLIT = 16, /* smaller numbers are tokens of their own in all configs */
    STEPS = 4, /* tokens for each further bit in the finest config */
    USED_TOKENS = SPLIT + STEPS * (TIT_PHOTO_NUMBER_BITS - 4),
};

static_assert(TIT_PHOTO_TOKENS % WIDTH == 0, "tokens fill whole vectors");
static_assert(TIT_ERROR_LEVELS <= 1 << (MAX_DEPTH - 1), "error levels fit the depth");

const tit_uint_config tit_photo_configs[TIT_PHOTO_CONFIGS] = {
    {.split = 4, .msb = 2, .lsb = 0},
    {.split = 4, .msb = 1, .lsb = 0},
    {.split = 4, .msb = 0, .lsb = 0},
};

static const float REGION_BITS = 40.0F; /* what a further region costs, in the tree and by blurring its code */
static const float SIGNED_CUT_BITS = 150.0F; /* a cut by size takes a question for each sign, and copies of a part */
static const float STEEP_CUT_BITS = 290.0F; /* a cut by four slopes takes eight of them */
static const float CODE_BITS = 20.0F; /* a code, and each of its tokens */
static const float TOKEN_BITS = 5.5F;
static const float UNSEEN_PART = 1.0F / 4096.0F; /* of a code's range, for a token that might come */

typedef uint32_t counts_lanes __attribute__((vector_size(WIDTH * sizeof(uint32_t))));
typedef int32_t int_lanes __attribute__((vector_size(WIDTH * sizeof(int32_t))));
typedef float float_lanes __attribute__((vector_size(WIDTH * sizeof(float))));

typedef struct token_floats {
    float of[TIT_PHOTO_TOKENS];
} token_floats;

/* The two sums that take the time in a plan, compiled once for any processor and once for a fast one. */
typedef struct arithmetic {
    float (*bits_of)(const tit_token_counts counts); /* in a code of their own, with the raw bits that follow */
    float (*price_of)(const tit_token_counts counts, const token_floats *prices);
} arithmetic;

typedef struct region {
    tit_token_counts counts[TIT_GUESSES];
    float center; /* the mean number of bits, by which regions are put in order at first */
    uint8_t guess;
    uint8_t code;
} region;

typedef struct planner {
    arithmetic a;
    const tit_box_counts *counts;
    const tit_plan_limits *limits;
    region *regions; /* room for as many as there are boxes */
    region **order;
    uint32_t region_count;
    uint16_t region_of[TIT_PHOTO_CELLS]; /* for each box; 0 for those that cannot come up */
} planner;

/* For up to 2^15, up to 2^17 and any number of pixels, and the same for light channels. */
static const tit_grid grids[2][3] = {
    {
        {.errors = 5, .befores = 3, .slopes = 3, .error = {0, 1, 4, 7, 10}, .before = {0, 1, 4}, .slope = {0, 1, 3}},
        {
            .errors = 8,
            .befores = 4,
            .slopes = 4,
            .error = {0, 1, 3, 5, 7, 9, 11, 12},
            .before = {0, 1, 3, 5},
            .slope = {0, 1, 3, 5},
        },
        {
            .errors = TIT_ERROR_LEVELS,
            .befores = TIT_BEFORE_LEVELS,
            .slopes = TIT_SLOPE_LEVELS,
            .error = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13},
            .before = {0, 1, 2, 3, 4, 5},
            .slope = {0, 1, 2, 3, 4, 5},
        },
    },
    {
        {
            .is_light = true,
            .errors = 2,
            .befores = 3,
            .slopes = 5,
            .error = {0, 2},
            .before = {0, 1, 4},
            .slope = {0, 1, 4, 7, 9},
        },
        {
            .is_light = true,
            .errors = 3,
            .befores = 4,
            .slopes = 7,
            .error = {0, 1, 3},
            .before = {0, 1, 3, 5},
            .slope = {0, 1, 2, 4, 6, 8, 9},
        },
        {
            .is_light = true,
            .errors = TIT_MISS_LEVELS,
            .befores = TIT_BEFORE_LEVELS,
            .slopes = TIT_STEEP_LEVELS,
            .error = {0, 1, 2, 3},
            .before = {0, 1, 2, 3, 4, 5},
            .slope = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10},
        },
    }};

const tit_grid *tit_photo_choose_grid(uint64_t pixels, bool is_light) {
    enum { SMALL = 1 << 15, MIDDLE = 1 << 17 };
    return &grids[is_light ? 1 : 0][(pixels <= SMALL) ? 0 : (pixels <= MIDDLE) ? 1 : 2];
}

/* The last part that starts at a level or below it, when the parts are gone through in their order. */
static uint32_t go_on(const uint8_t *starts, uint32_t count, uint32_t part, uint32_t level) {
    return (part + 1U < count && starts[part + 1U] == level) ? part + 1U : part;
}

void tit_grid_list_boxes(const tit_grid *g, uint16_t box_of[TIT_CHANNEL_CELLS]) {
    const uint32_t errors = g->is_light ? TIT_MISS_LEVELS : TIT_ERROR_LEVELS;
    uint32_t error = 0;
    for (uint32_t e = 0; e < errors; ++e) {
        error = go_on(g->error, g->errors, error, e);
        uint32_t before = 0;
        for (uint32_t b = 0; b < TIT_BEFORE_LEVELS; ++b) {
            before = go_on(g->before, g->befores, before, b);
            uint32_t slope = 0;
            for (uint32_t l = 0; l < tit_slope_levels(g->is_light); ++l) {
                slope = go_on(g->slope, g->slopes, slope, l);
                *box_of++ = (uint16_t)((error * g->befores + before) * g->slopes + slope);
            }
        }
    }
}

static const token_floats raw_bits = {{
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 3, 3, 3, 3,
    4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9,
}};

/* The logarithm to the base 2, to about three digits. */
static inline float log2_of(float v) {
    int32_t bits;
    memcpy(&bits, &v, sizeof bits);
    const int32_t whole = (bits >> 23) - 127;
    bits = (bits & 0x7FFFFF) | 0x3F800000;
    memcpy(&v, &bits, sizeof v);
    const float x = v - 1.0F;
    return (float)whole + x * (1.438073F + x * (-0.674767F + x * (0.317001F + x * -0.080307F)));
}

static inline float sum_lanes(const float_lanes *v) {
    float lanes[WIDTH];
    memcpy(lanes, v, sizeof lanes);
    return ((lanes[0] + lanes[4]) + (lanes[1] + lanes[5])) + ((lanes[2] + lanes[6]) + (lanes[3] + lanes[7]));
}

/* The bits that these counts take in a code of their own, with the raw bits that follow. */
static inline __attribute__((always_inline)) float sum_bits(const tit_token_counts counts) {
    float_lanes bits = {0};
    counts_lanes totals = {0};
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; t += WIDTH) {
        counts_lanes c;
        float_lanes raw;
        memcpy(&c, counts + t, sizeof c);
        memcpy(&raw, raw_bits.of + t, sizeof raw);
        totals += c;
        const float_lanes count = __builtin_convertvector((int_lanes)c, float_lanes);
        const int_lanes image = (int_lanes)count;
        const float_lanes whole = __builtin_convertvector((image >> 23) - 127, float_lanes);
        const float_lanes x = (float_lanes)((image & 0x7FFFFF) | 0x3F800000) - 1.0F;
        const float_lanes curve = x * (1.438073F + x * (-0.674767F + x * (0.317001F + x * -0.080307F)));
        bits += count * (raw - (whole + curve));
    }
    uint32_t total = 0;
    for (uint32_t i = 0; i < WIDTH; ++i) {
        total += totals[i];
    }
    return (total == 0U) ? 0.0F : sum_lanes(&bits) + (float)total * log2_of((float)total);
}

static inline __attribute__((always_inline)) float sum_prices(const tit_token_counts counts,
                                                              const token_floats *prices) {
    float_lanes bits = {0};
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; t += WIDTH) {
        int_lanes c;
        float_lanes price;
        memcpy(&c, counts + t, sizeof c);
        memcpy(&price, prices->of + t, sizeof price);
        bits += __builtin_convertvector(c, float_lanes) * price;
    }
    return sum_lanes(&bits);
}

static float bits_plainly(const tit_token_counts counts) {
    return sum_bits(counts);
}

static float price_plainly(const tit_token_counts counts, const token_floats *prices) {
    return sum_prices(counts, prices);
}

#if TIT_X86
TIT_AVX2 static float bits_fast(const tit_token_counts counts) {
    return sum_bits(counts);
}

TIT_AVX2 static float price_fast(const tit_token_counts counts, const token_floats *prices) {
    return sum_prices(counts, prices);
}
#endif

static arithmetic choose_arithmetic(bool plain) {
#if TIT_X86
    if (!plain) {
        return (arithmetic){.bits_of = bits_fast, .price_of = price_fast};
    }
#endif
    (void)plain;
    return (arithmetic){.bits_of = bits_plainly, .price_of = price_plainly};
}

static void add_counts(tit_token_counts sum, const tit_token_counts more) {
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
        sum[t] += more[t];
    }
}

static void add_pair(tit_box_counts *sum, const tit_box_counts *more) {
    for (uint32_t g = 0; g < TIT_GUESSES; ++g) {
        add_counts(sum->of[g], more->of[g]);
    }
}

typedef struct cutter {
    arithmetic a;
    const tit_box_counts *counts;
    const tit_grid *grid;
    float share;
    uint32_t before_last; /* the highest level of the channel before that comes up */
} cutter;

typedef tit_box_counts slope_box[TIT_MOST_SLOPE_LEVELS];
typedef slope_box before_box[TIT_BEFORE_LEVELS];

static uint8_t best_guess(const arithmetic *a, const tit_token_counts counts[TIT_GUESSES]) {
    const bool gradient = a->bits_of(counts[TIT_GUESS_GRADIENT]) < a->bits_of(counts[TIT_GUESS_WEIGHTED]);
    return gradient ? TIT_GUESS_GRADIENT : TIT_GUESS_WEIGHTED;
}

static float region_cost(const cutter *c, const tit_box_counts *counts) {
    const float gradient = c->a.bits_of(counts->of[TIT_GUESS_GRADIENT]);
    const float weighted = c->a.bits_of(counts->of[TIT_GUESS_WEIGHTED]);
    return ((weighted < gradient) ? weighted : gradient) * c->share + REGION_BITS;
}

typedef struct slope_cut {
    uint16_t apart;
    float cost;
} slope_cut;

/* Undoes the cuts that save least, until there are few enough. */
static void undo_cuts(const cutter *c, const slope_box levels, float cut_bits, slope_cut *cut) {
    while (__builtin_popcount(cut->apart) > MOST_STEEP_CUTS) {
        tit_box_counts last = {{{0}}}; /* what lies between the last two cuts */
        tit_box_counts here = levels[0];
        float last_cost = 0.0F;
        float least = 0.0F;
        uint32_t cheapest = 0;
        for (uint32_t level = 1, start = 0; level <= c->grid->slopes; ++level) {
            if (level < c->grid->slopes && (cut->apart >> (level - 1U) & 1U) == 0U) {
                add_pair(&here, &levels[level]);
                continue;
            }
            const float cost = region_cost(c, &here);
            add_pair(&last, &here);
            const float more = region_cost(c, &last) - cost - last_cost - cut_bits;
            if (start > 0U && (cheapest == 0U || more < least)) {
                least = more;
                cheapest = start;
            }
            last = here;
            last_cost = cost;
            start = level;
            here = (level < c->grid->slopes) ? levels[level] : here;
        }
        cut->apart &= (uint16_t)~(1U << (cheapest - 1U));
        cut->cost += least;
    }
}

static slope_cut cut_slopes(const cutter *c, const slope_box levels) {
    const float cut_bits = c->grid->is_light ? STEEP_CUT_BITS : SIGNED_CUT_BITS;
    tit_box_counts below = levels[0];
    slope_cut cut = {.cost = region_cost(c, &below)};
    for (uint32_t level = 1; level < c->grid->slopes; ++level) {
        const float apart = cut.cost + region_cost(c, &levels[level]) + cut_bits;
        add_pair(&below, &levels[level]);
        const float together = region_cost(c, &below);
        if (apart < together) {
            cut.apart |= (uint16_t)(1U << (level - 1U));
            cut.cost = apart;
        } else {
            cut = (slope_cut){.cost = together};
        }
    }
    if (c->grid->is_light) {
        undo_cuts(c, levels, cut_bits, &cut);
    }
    return cut;
}

/* Cuts a part of the errors, which begins at the level error, by the levels first to last. Adds up their counts. */
static float cut_before(const cutter *c, const before_box box, uint32_t first, uint32_t last, uint32_t error,
                        tit_channel_cuts *cuts, slope_box sum) {
    float parts = 0.0F;
    const uint32_t middle = (first + last + 1U) / 2U;
    if (first == last) {
        memcpy(sum, box[first], c->grid->slopes * sizeof *sum);
    } else {
        slope_box upper;
        parts = cut_before(c, box, first, middle - 1U, error, cuts, sum) +
                cut_before(c, box, middle, last, error, cuts, upper) + REGION_BITS / 2.0F;
        for (uint32_t level = 0; level < c->grid->slopes; ++level) {
            add_pair(&sum[level], &upper[level]);
        }
    }
    const slope_cut whole = cut_slopes(c, sum);
    if (first != last && parts < whole.cost) {
        cuts->before[error][middle] = true;
        return parts;
    }
    for (uint32_t i = first + 1U; i <= last; ++i) {
        cuts->before[error][i] = false;
    }
    cuts->slopes[error][first] = whole.apart;
    return whole.cost;
}

/* The same for the errors. boxes has room for a box at each depth, and the counts are added up in the first. */
static float cut_errors(const cutter *c, uint32_t first, uint32_t last, tit_channel_cuts *cuts, before_box *boxes) {
    float parts = 0.0F;
    const uint32_t middle = (first + last + 1U) / 2U;
    if (first == last) {
        const uint32_t slopes = c->grid->slopes;
        for (uint32_t b = 0; b <= c->before_last; ++b) {
            const tit_box_counts *from = &c->counts[(first * c->grid->befores + b) * slopes];
            memcpy(boxes[0][b], from, slopes * sizeof *from);
        }
    } else {
        const float lower = cut_errors(c, first, middle - 1U, cuts, boxes); /* before the other, whose boxes it uses */
        parts = lower + cut_errors(c, middle, last, cuts, boxes + 1) + SIGNED_CUT_BITS;
        for (uint32_t b = 0; b <= c->before_last; ++b) {
            for (uint32_t l = 0; l < c->grid->slopes; ++l) {
                add_pair(&boxes[0][b][l], &boxes[1][b][l]);
            }
        }
    }
    tit_channel_cuts whole = {{0}, {{0}}, {{0}}};
    slope_box sum;
    const float cost = cut_before(c, (const slope_box *)boxes[0], 0U, c->before_last, first, &whole, sum);
    if (first != last && parts < cost) {
        cuts->error[middle] = true;
        return parts;
    }
    for (uint32_t i = first + 1U; i <= last; ++i) {
        cuts->error[i] = false;
    }
    memcpy(cuts->before[first], whole.before[first], sizeof whole.before[first]);
    memcpy(cuts->slopes[first], whole.slopes[first], sizeof whole.slopes[first]);
    return cost;
}

/* A token that no number has, so often that its raw bits outweigh all else, and yet all boxes add up in 32 bits. */
void tit_photo_forbid_weighted(tit_box_counts *box) {
    static_assert((int)USED_TOKENS < (int)TIT_PHOTO_TOKENS, "a token is left over");
    static_assert((int)TIT_CHANNEL_CELLS <= 1 << 10, "the sum fits");
    box->of[TIT_GUESS_WEIGHTED][TIT_PHOTO_TOKENS - 1] = UINT32_C(1) << 21U;
}

void tit_photo_cut_channel(tit_channel_cuts *cuts, const tit_box_counts *counts, uint32_t channel,
                           const tit_plan_limits *limits) {
    const tit_grid *grid = tit_grid_of(limits, channel);
    const cutter c = {
        .a = choose_arithmetic(limits->plain),
        .counts = counts,
        .grid = grid,
        .share = limits->share,
        .before_last = tit_has_before(channel) ? grid->befores - 1U : 0U,
    };
    before_box boxes[MAX_DEPTH];
    memset(cuts, 0, sizeof *cuts);
    (void)cut_errors(&c, 0U, grid->errors - 1U, cuts, boxes);
}

/* Gives each cell the region that the cuts put it in. */
static void find_regions(planner *p, uint32_t channel, const tit_channel_cuts *cuts) {
    const tit_grid *grid = tit_grid_of(p->limits, channel);
    const uint32_t before_levels = tit_has_before(channel) ? grid->befores : 1U;
    const uint32_t channel_boxes = channel * p->limits->boxes;
    uint32_t error_part = 0;
    uint16_t seen[TIT_ERROR_LEVELS][TIT_BEFORE_LEVELS][TIT_MOST_SLOPE_LEVELS] = {
        {{0}}}; /* a region's number plus one */
    for (uint32_t e = 0; e < grid->errors; ++e) {
        error_part = cuts->error[e] ? e : error_part;
        uint32_t before_part = 0;
        for (uint32_t b = 0; b < before_levels; ++b) {
            before_part = cuts->before[error_part][b] ? b : before_part;
            const uint32_t apart = cuts->slopes[error_part][before_part];
            uint32_t slope_part = 0;
            for (uint32_t l = 0; l < grid->slopes; ++l) {
                slope_part = (l > 0U && (apart >> (l - 1U) & 1U) != 0U) ? l : slope_part;
                uint16_t *number = &seen[error_part][before_part][slope_part];
                if (*number == 0U) {
                    p->regions[p->region_count] = (region){0};
                    *number = (uint16_t)++p->region_count;
                }
                const uint32_t box = channel_boxes + (e * grid->befores + b) * grid->slopes + l;
                p->region_of[box] = (uint16_t)(*number - 1U);
                for (uint32_t g = 0; g < TIT_GUESSES; ++g) {
                    add_counts(p->regions[*number - 1U].counts[g], p->counts[box].of[g]);
                }
            }
        }
    }
}

static int by_center(const void *a, const void *b) {
    const region *left = *(const region *const *)a;
    const region *right = *(const region *const *)b;
    return (left->center > right->center) - (left->center < right->center);
}

static uint32_t total_of(const tit_token_counts counts) {
    uint32_t total = 0;
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
        total += counts[t];
    }
    return total;
}

typedef struct code_set {
    tit_token_counts counts[TIT_PHOTO_MAX_CODES];
    uint32_t count;
} code_set;

static void count_codes(const planner *p, code_set *codes) {
    memset(codes->counts, 0, sizeof codes->counts);
    for (uint32_t i = 0; i < p->region_count; ++i) {
        const region *r = &p->regions[i];
        add_counts(codes->counts[r->code], r->counts[r->guess]);
    }
}

/* Moves each region to the code that suits it best. */
static void assign_codes(planner *p, const code_set *codes) {
    static const float RARE = 0.05F;
    token_floats prices[TIT_PHOTO_MAX_CODES];
    for (uint32_t c = 0; c < codes->count; ++c) {
        const float whole = log2_of((float)total_of(codes->counts[c]) + RARE * (float)TIT_PHOTO_TOKENS);
        for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
            prices[c].of[t] = whole - log2_of((float)codes->counts[c][t] + RARE);
        }
    }
    for (uint32_t i = 0; i < p->region_count; ++i) {
        region *r = &p->regions[i];
        float least = 0.0F;
        for (uint32_t c = 0; c < codes->count; ++c) {
            const float bits = p->a.price_of(r->counts[r->guess], &prices[c]);
            if (c == 0U || bits < least) {
                least = bits;
                r->code = (uint8_t)c;
            }
        }
    }
}

static float code_cost(const planner *p, const tit_token_counts counts) {
    uint32_t used = 0;
    for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
        used += (counts[t] != 0U) ? 1U : 0U;
    }
    return CODE_BITS + (float)used * TOKEN_BITS + p->a.bits_of(counts) * p->limits->share;
}

static float cost_together(const planner *p, const code_set *codes, uint32_t a, uint32_t b) {
    tit_token_counts both;
    memcpy(both, codes->counts[a], sizeof both);
    add_counts(both, codes->counts[b]);
    return code_cost(p, both);
}

/* Joins codes while that saves more in their descriptions than it costs. */
static void join_codes(planner *p, code_set *codes) {
    float cost[TIT_PHOTO_MAX_CODES];
    float together[TIT_PHOTO_MAX_CODES][TIT_PHOTO_MAX_CODES]; /* the greater number first */
    for (uint32_t a = 0; a < codes->count; ++a) {
        cost[a] = code_cost(p, codes->counts[a]);
        for (uint32_t b = 0; b < a; ++b) {
            together[a][b] = cost_together(p, codes, a, b);
        }
    }
    for (;;) {
        float best = 0.0F;
        uint32_t from = 0;
        uint32_t to = 0;
        for (uint32_t a = 1; a < codes->count; ++a) {
            for (uint32_t b = 0; b < a; ++b) {
                const float more = together[a][b] - cost[a] - cost[b];
                if (more < best) {
                    best = more;
                    from = a;
                    to = b;
                }
            }
        }
        if (from == to) {
            return;
        }
        const uint32_t last = --codes->count;
        add_counts(codes->counts[to], codes->counts[from]);
        cost[to] = together[from][to];
        if (from != last) {
            memcpy(codes->counts[from], codes->counts[last], sizeof codes->counts[last]);
            cost[from] = cost[last];
            for (uint32_t b = 0; b < last; ++b) {
                if (b != from) {
                    together[(b > from) ? b : from][(b > from) ? from : b] = together[last][b];
                }
            }
        }
        for (uint32_t b = 0; b < last; ++b) {
            if (b != to) {
                together[(b > to) ? b : to][(b > to) ? to : b] = cost_together(p, codes, to, b);
            }
        }
        for (uint32_t i = 0; i < p->region_count; ++i) {
            uint8_t *code = &p->regions[i].code;
            *code = (*code == from) ? (uint8_t)to : *code;
            *code = (*code == last) ? (uint8_t)from : *code;
        }
    }
}

/* Regions in the order of their numbers' sizes, cut into runs of equal weight, are where the codes start from. */
static void share_codes(planner *p, code_set *codes) {
    region **order = p->order;
    float weight = 0.0F;
    for (uint32_t i = 0; i < p->region_count; ++i) {
        region *r = &p->regions[i];
        r->guess = best_guess(&p->a, (const tit_token_counts *)r->counts);
        const float total = (float)total_of(r->counts[r->guess]);
        r->center = p->a.bits_of(r->counts[r->guess]) / (total + 1.0F);
        weight += total + 16.0F;
        order[i] = r;
    }
    qsort(order, p->region_count, sizeof *order, by_center);
    codes->count = (p->region_count < p->limits->most_codes) ? p->region_count : p->limits->most_codes;
    float done = 0.0F;
    for (uint32_t i = 0; i < p->region_count; ++i) {
        const uint32_t code = (uint32_t)(done / weight * (float)codes->count);
        order[i]->code = (uint8_t)((code < codes->count) ? code : codes->count - 1U);
        done += (float)total_of(order[i]->counts[order[i]->guess]) + 16.0F;
    }
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        count_codes(p, codes);
        assign_codes(p, codes);
    }
    count_codes(p, codes);
    join_codes(p, codes);
}

/* Counts for a coarser config: this many tokens of the finest one become one. */
static void join_tokens(const tit_token_counts fine, uint32_t joined, tit_token_counts coarse) {
    memset(coarse, 0, sizeof(tit_token_counts));
    memcpy(coarse, fine, SPLIT * sizeof *fine);
    for (uint32_t t = SPLIT; t < TIT_PHOTO_TOKENS; ++t) {
        coarse[SPLIT + (t - SPLIT) / joined] += fine[t];
    }
}

/* Chooses the config of each code. Where not all pixels were seen, any number may come, so each token gets a place. */
static void choose_configs(const planner *p, const code_set *codes, tit_photo_plan *plan) {
    const float share = p->limits->share;
    const bool saw_all = p->limits->share <= 1.0F;
    plan->codes = codes->count;
    for (uint32_t c = 0; c < codes->count; ++c) {
        float least = 0.0F;
        const float total = (float)total_of(codes->counts[c]);
        const uint32_t weight = (saw_all || total > 3e7F) ? 1U : 64U; /* beside which an unseen token is as good as 0 */
        for (uint32_t i = 0; i < TIT_PHOTO_CONFIGS; ++i) {
            const uint32_t joined = 1U << i;
            const uint32_t tokens = SPLIT + (USED_TOKENS - SPLIT) / joined;
            tit_token_counts counts;
            join_tokens(codes->counts[c], joined, counts);
            float bits = total * log2_of(total + 1.0F);
            uint32_t used = 0;
            for (uint32_t t = 0; t < tokens; ++t) {
                const uint32_t further = (t < SPLIT) ? 0U : (t - SPLIT) * joined / STEPS + 2U + i;
                bits += (float)counts[t] * ((float)further - log2_of((float)counts[t]));
                used += (counts[t] != 0U) ? 1U : 0U;
            }
            bits = bits * share + (float)used * TOKEN_BITS;
            if (!saw_all) {
                bits += (float)(tokens - used) * (UNSEEN_PART * 1.4427F * total * share + TOKEN_BITS / 2.0F);
            }
            if (i == 0U || bits < least) {
                least = bits;
                plan->configs[c] = (uint8_t)i;
                for (uint32_t t = 0; t < TIT_PHOTO_TOKENS; ++t) {
                    const bool unseen = !saw_all && t < tokens && counts[t] == 0U;
                    plan->counts[c][t] = unseen ? 1U : counts[t] * weight;
                }
            }
        }
    }
}

/* A tree under construction. Parts that end alike are not told apart. */
typedef struct tree_builder {
    const planner *p;
    const tit_grid *grid; /* of the channel */
    const tit_channel_cuts *cuts;
    tit_tree *tree;
    uint16_t *leaves; /* below each node, when all is written out */
    uint32_t channel;
} tree_builder;

static const uint32_t NO_NODE = UINT32_MAX;
static const tit_property ERROR_BEFORE = (tit_property)(TIT_BEFORE + 2);

static bool is_same_leaf(const tit_tree *tree, uint32_t a, uint32_t b) {
    const tit_node *left = &tree->nodes[a];
    const tit_node *right = &tree->nodes[b];
    return left->property == TIT_LEAF && right->property == TIT_LEAF && left->data.leaf.code == right->data.leaf.code &&
           left->data.leaf.predictor == right->data.leaf.predictor;
}

/* A question between two parts, or one of them when there is nothing to ask. */
static uint32_t ask(const tree_builder *b, tit_property property, int32_t threshold, uint32_t above, uint32_t below) {
    tit_tree *tree = b->tree;
    if (above == NO_NODE || below == NO_NODE || tree->count == TIT_TREE_NODES ||
        b->leaves[above] + b->leaves[below] > TIT_TREE_LEAVES) {
        return NO_NODE;
    }
    if (is_same_leaf(tree, above, below)) {
        return below;
    }
    const uint32_t node = tit_add_question(tree, property, threshold);
    tree->nodes[node].data.question.above = (uint16_t)above;
    tree->nodes[node].data.question.below = (uint16_t)below;
    b->leaves[node] = (uint16_t)(b->leaves[above] + b->leaves[below]);
    return node;
}

static uint32_t add_region(const tree_builder *b, uint32_t box) {
    static const tit_predictor predictors[TIT_GUESSES] = {
        [TIT_GUESS_WEIGHTED] = TIT_PREDICT_WEIGHTED,
        [TIT_GUESS_GRADIENT] = TIT_PREDICT_GRADIENT,
    };
    const region *r = &b->p->regions[b->p->region_of[box]];
    if (b->tree->count == TIT_TREE_NODES) {
        return NO_NODE;
    }
    const bool is_mean = b->p->limits->is_light[b->channel] && r->guess == (uint8_t)TIT_GUESS_WEIGHTED;
    const tit_predictor predictor = is_mean ? TIT_PREDICT_MEAN : predictors[r->guess];
    const uint32_t node = tit_add_leaf(b->tree, predictor, 0, r->code);
    b->leaves[node] = 1U;
    return node;
}

static uint32_t build_slopes(const tree_builder *b, uint32_t error, uint32_t before) {
    const uint32_t apart = b->cuts->slopes[error][before];
    const tit_grid *grid = b->grid;
    const int16_t *limits = grid->is_light ? tit_steep_limits : tit_slope_limits;
    const uint32_t box = b->channel * b->p->limits->boxes + (error * grid->befores + before) * grid->slopes;
    uint32_t node = add_region(b, box);
    for (uint32_t level = 1; level < grid->slopes; ++level) {
        if ((apart >> (level - 1U) & 1U) == 0U) {
            continue;
        }
        const int32_t limit = limits[grid->slope[level] - 1U];
        const uint32_t steep = add_region(b, box + level);
        if (grid->is_light) {
            node = ask(b, TIT_UPPER_SLOPE, -limit - 1, node, steep);
            node = ask(b, TIT_UPPER_SLOPE, limit, steep, node);
            node = ask(b, TIT_RIGHT_SLOPE, -limit - 1, node, steep);
            node = ask(b, TIT_RIGHT_SLOPE, limit, steep, node);
        }
        node = ask(b, TIT_UP_SLOPE, -limit - 1, node, steep);
        node = ask(b, TIT_UP_SLOPE, limit, steep, node);
        node = ask(b, TIT_LEFT_SLOPE, -limit - 1, node, steep);
        node = ask(b, TIT_LEFT_SLOPE, limit, steep, node);
    }
    return node;
}

/* Cuts of the levels first to last into parts, in the middle first. */
static uint32_t build_before(const tree_builder *b, uint32_t error, const uint32_t *starts, uint32_t count) {
    if (count == 1U) {
        return build_slopes(b, error, starts[0]);
    }
    const uint32_t half = count / 2U;
    const uint32_t below = build_before(b, error, starts, half);
    const uint32_t above = build_before(b, error, starts + half, count - half);
    return ask(b, ERROR_BEFORE, tit_before_limits[b->grid->before[starts[half]] - 1U], above, below);
}

static uint32_t build_error_part(const tree_builder *b, uint32_t error) {
    uint32_t starts[TIT_BEFORE_LEVELS] = {0};
    uint32_t count = 1;
    for (uint32_t i = 1; i < b->grid->befores; ++i) {
        if (b->cuts->before[error][i]) {
            starts[count++] = i;
        }
    }
    return build_before(b, error, starts, count);
}

/* A part of the signed errors: a start among the levels, the sign, and the tree for it, which both signs share. */
typedef struct error_part {
    uint32_t level;
    uint32_t node;
    bool negative;
} error_part;

static uint32_t build_errors(const tree_builder *b, const error_part *parts, uint32_t count) {
    if (count == 1U) {
        return parts[0].node;
    }
    const uint32_t half = count / 2U;
    const uint32_t below = build_errors(b, parts, half);
    const uint32_t above = build_errors(b, parts + half, count - half);
    const error_part cut = parts[half].negative || parts[half].level == 0U ? parts[half - 1U] : parts[half];
    const bool is_light = b->p->limits->is_light[b->channel];
    const int32_t limit = (is_light ? tit_miss_limits : tit_error_limits)[b->grid->error[cut.level] - 1U];
    return ask(b, is_light ? TIT_LEFT_LESS_GUESS : TIT_WEIGHTED_ERROR, cut.negative ? -limit - 1 : limit, above, below);
}

static uint32_t build_channel(const tree_builder *b) {
    error_part parts[TIT_ERROR_LEVELS * 2 - 1];
    uint32_t count = 0;
    uint32_t middle = 0;
    for (uint32_t e = 1; e < b->grid->errors; ++e) {
        middle += b->cuts->error[e] ? 1U : 0U;
    }
    parts[middle] = (error_part){.node = build_error_part(b, 0U)};
    for (uint32_t e = 1; e < b->grid->errors; ++e) {
        if (b->cuts->error[e]) {
            count += 1U;
            parts[middle + count] = (error_part){.level = e, .node = build_error_part(b, e)};
            parts[middle - count] = parts[middle + count];
            parts[middle - count].negative = true;
        }
    }
    return build_errors(b, parts, middle * 2U + 1U);
}

static bool asks_only(const tit_tree *tree, uint32_t node, tit_property property) {
    const tit_node *n = &tree->nodes[node];
    return n->property == TIT_LEAF || (n->property == property && asks_only(tree, n->data.question.above, property) &&
                                       asks_only(tree, n->data.question.below, property));
}

/* jxl-oxide 0.12 loses the channel before when nothing else is asked about, so another question comes first. */
static uint32_t guard_channel(const tree_builder *b, uint32_t node) {
    enum { NEVER = 1 << 16 }; /* no error is as large */
    const tit_tree *tree = b->tree;
    if (node == NO_NODE || tree->nodes[node].property != ERROR_BEFORE || !asks_only(tree, node, ERROR_BEFORE)) {
        return node;
    }
    uint32_t leaf = node;
    while (tree->nodes[leaf].property != TIT_LEAF) {
        leaf = tree->nodes[leaf].data.question.below;
    }
    return ask(b, b->p->limits->is_light[b->channel] ? TIT_LEFT_LESS_GUESS : TIT_WEIGHTED_ERROR, NEVER, leaf, node);
}

/* The root has to be the first node. False when the tree is larger than a reader takes. */
static bool build_tree(const planner *p, const tit_channel_cuts *cuts, tit_tree *tree) {
    uint16_t leaves[TIT_TREE_NODES];
    tree->count = 0;
    (void)tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, 0U);
    uint32_t node = NO_NODE;
    for (uint32_t c = 0; c < p->limits->channels; ++c) {
        const tree_builder b = {
            .p = p,
            .grid = tit_grid_of(p->limits, c),
            .cuts = &cuts[c],
            .tree = tree,
            .leaves = leaves,
            .channel = c,
        };
        const uint32_t next = guard_channel(&b, build_channel(&b));
        node = (c == 0U) ? next : ask(&b, TIT_CHANNEL, (int32_t)c - 1, next, node);
        if (node == NO_NODE) {
            return false;
        }
    }
    tree->nodes[0] = tree->nodes[node];
    return leaves[node] <= p->limits->max_leaves;
}

/* Cuts the channels into fewer regions until the tree is small enough. */
static void plan_regions(planner *p, code_set *codes, const tit_channel_cuts *cuts, tit_tree *tree) {
    const tit_plan_limits *limits = p->limits;
    const uint32_t boxes = limits->boxes;
    tit_channel_cuts fewer[TIT_PHOTO_CHANNELS];
    tit_plan_limits stricter = *limits;
    for (;;) {
        p->region_count = 0;
        memset(p->region_of, 0, sizeof p->region_of);
        for (uint32_t c = 0; c < limits->channels; ++c) {
            find_regions(p, c, &cuts[c]);
        }
        share_codes(p, codes);
        if (build_tree(p, cuts, tree)) {
            return;
        }
        /* Counts that weigh less are cut into fewer regions. */
        stricter.share *= 0.5F;
        for (uint32_t c = 0; c < limits->channels; ++c) {
            tit_photo_cut_channel(&fewer[c], p->counts + (size_t)c * boxes, c, &stricter);
        }
        cuts = fewer;
    }
}

bool tit_photo_make_plan(tit_photo_plan *plan, const tit_box_counts *counts, const tit_channel_cuts *cuts,
                         const tit_plan_limits *limits) {
    const uint32_t boxes = limits->channels * limits->boxes;
    planner p = {
        .a = choose_arithmetic(limits->plain),
        .counts = counts,
        .limits = limits,
        .regions = tit_new(boxes * sizeof *p.regions),
        .order = tit_new(boxes * sizeof *p.order),
    };
    const bool ok = p.regions != NULL && p.order != NULL;
    if (ok) {
        code_set codes;
        plan_regions(&p, &codes, cuts, &plan->tree);
        choose_configs(&p, &codes, plan);
        for (uint32_t box = 0; box < boxes; ++box) {
            const region *r = &p.regions[p.region_of[box]];
            plan->boxes[box] = (tit_cell_plan){.code = r->code, .guess = r->guess};
        }
    }
    tit_drop(p.regions);
    tit_drop(p.order);
    return ok;
}
