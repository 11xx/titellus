#include "read_by_sets.h"

#include "cpu.h"
#include "read_leaf_parts.h"
#include "read_leaf_sets.h"
#include "read_number.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    REACH = TIT_SET_REACH,
    SAMPLE = TIT_SET_SAMPLE,
    LARGEST_ERROR = 1 << 20, /* of the weighted predictor, so that its sums fit into 32 bits */
    EDGE = 2, /* columns at both ends of a row where the weighted predictor lacks neighbours */
    LEAST_SAMPLES = 1 << 14, /* of a plane that is worth touching the memory of its tables for, */
    LEAST_NODE_SAMPLES = 4, /* and as many for each node of the tree */
    GUESSES = 16,
    PLAIN_ABOVE = 4, /* values of the row above */
    MOST_ABOVE = PLAIN_ABOVE + 2 * TIT_SET_BEFORE + 2, /* with row and column */
    SIMPLE = (1 << (TIT_PREDICT_GRADIENT + 1)) - 1, /* the first six predictors */
};

/* A way through a row above and the one to be read. */
typedef uint32_t (*row_reader)(tit_set_reader *r, uint32_t y, int32_t *row);

/* What everything but the sample to the left says about the parts of a tree at a column. */
typedef struct above_parts {
    uint64_t allowed;
    uint16_t places[MOST_ABOVE]; /* of the sets that said so */
} above_parts;

struct tit_set_reader {
    const tit_plane *plane;
    const tit_plane *earlier[TIT_SET_BEFORE];
    uint32_t earlier_count;
    const tit_coding *coding;
    tit_symbols *symbols;
    tit_in *in;
    tit_leaf_sets *sets; /* or null when there are */
    tit_leaf_parts *parts;
    const tit_set_stretch *rows;
    uint32_t predictors;
    tit_weighted *weighted; /* or null when nothing is */
    uint64_t *above; /* a set for each column: what everything but the sample to the left allows, */
    struct above_parts *above_parts; /* or this for parts */
    row_reader read;
    uint32_t above_count; /* of places */
    uint32_t row_stretch;
};

static bool is_small(const int32_t *row, uint32_t width) {
    uint32_t outside = 0;
    for (uint32_t x = 0; x < width; ++x) {
        outside |= (uint32_t)((uint32_t)row[x] + (uint32_t)SAMPLE > 2U * SAMPLE);
    }
    return outside == 0U;
}

typedef uint16_t level_list[TIT_SET_LIST];

/* Where the set for this value lies, or how far on from the one of another value. */
TIT_NUMBER_INLINE size_t place_of(const level_list *levels, tit_set_axis axis, ptrdiff_t value) {
    return levels[axis][value + REACH];
}

/* How far the gradient missed a sample of an earlier channel, whose neighbours are given. */
TIT_NUMBER_INLINE int32_t miss_before(const int32_t *here, const int32_t *over, uint32_t x) {
    const int32_t left = (x > 0U) ? here[x - 1U] : 0;
    return here[x] - tit_gradient(left, over[x], (x > 0U) ? over[x - 1U] : left);
}

/* What the loop over a row needs, held where the compiler sees that nothing in the loop changes it. */
typedef struct row_view {
    const level_list *levels;
    const tit_leaf_answer *answers;
    const uint64_t *sets;
    const uint64_t *above;
    const tit_leaf_parts *parts; /* or null */
    const above_parts *above_parts;
    uint32_t above_count; /* of places */
    const int32_t *up;
    const int32_t *up_up;
    int32_t *row;
    size_t width;
    tit_packed_codes codes;
    tit_weighted *weighted;
    tit_symbols *symbols;
} row_view;

/* Where the way through a row has come to, with the samples around it. */
typedef struct row_cursor {
    tit_in in;
    size_t x;
    ptrdiff_t left;
    ptrdiff_t before; /* the one to the left of that */
    ptrdiff_t up_left;
    ptrdiff_t guess; /* of the gradient, for the sample to the left */
    uint32_t state;
} row_cursor;

/* Which loop to take. */
typedef struct row_kind {
    bool is_simple; /* only the first six predictors, and perhaps the weighted one */
    bool copies;
    bool is_weighted;
    bool asks_little; /* of the sample to the left only how far it is from its upper one, and where the gradient is */
} row_kind;

static inline row_view open_view(const tit_set_reader *r, uint32_t y, int32_t *row) {
    const tit_leaf_sets *sets = r->sets;
    const tit_leaf_parts *parts = r->parts;
    const int32_t *up = row - r->plane->stride;
    return (row_view){
        .levels = (parts != NULL) ? parts->levels : sets->levels,
        .answers = (parts != NULL) ? parts->answers : sets->answers,
        .sets = (parts != NULL) ? parts->sets_of : sets->sets,
        .above = r->above,
        .parts = parts,
        .above_parts = r->above_parts,
        .above_count = r->above_count,
        .up = up,
        .up_up = (y > 1U) ? up - r->plane->stride : up,
        .row = row,
        .width = r->plane->width,
        .codes = tit_packed_codes_of(r->coding),
        .weighted = r->weighted,
        .symbols = r->symbols,
    };
}

TIT_NUMBER_INLINE ptrdiff_t size_of(ptrdiff_t v) {
    return (v < 0) ? -v : v;
}

TIT_NUMBER_INLINE int32_t larger_error(int32_t a, int32_t b) {
    return (size_of(b) > size_of(a)) ? b : a;
}

/* The largest error nearby of a sample away from the ends of its row, kept within what tables hold. */
TIT_NUMBER_INLINE int32_t find_error(const tit_weighted *w, size_t x) {
    const int32_t *up = w->errors[1] + x;
    const int32_t above = larger_error(larger_error(up[0], up[-1]), up[1]);
    int32_t error = larger_error(w->errors[0][x - 1U], above);
    error = (error < -REACH) ? -REACH : error;
    return (error > REACH) ? REACH : error;
}

/* Samples around one away from the ends of its row, in eighths, and how far predictions of them were off. */
typedef struct weighted_near {
    int32_t left;
    int32_t up;
    int32_t up_left;
    int32_t up_right;
    int32_t up_up;
    int32_t error_left;
    const int32_t *errors; /* of the sample above */
} weighted_near;

TIT_NUMBER_INLINE weighted_near near_of(const tit_weighted *w, size_t x, const int32_t *row, const int32_t *over,
                                        int32_t up_up) {
    return (weighted_near){
        .left = row[x - 1U] * 8,
        .up = over[x] * 8,
        .up_left = over[x - 1U] * 8,
        .up_right = over[x + 1U] * 8,
        .up_up = up_up * 8,
        .error_left = w->errors[0][x - 1U],
        .errors = w->errors[1] + x,
    };
}

/* One of the four guesses of tit_weighted_predict. */
TIT_NUMBER_INLINE int32_t make_guess(const tit_weights *c, const weighted_near *n, uint32_t guess) {
    const int32_t *errors = n->errors;
    const int32_t both = errors[0] + n->error_left;
    switch (guess) {
    case 0:
        return n->left + n->up_right - n->up;
    case 1:
        return n->up - (((both + errors[1]) * c->up_share) >> 5);
    case 2:
        return n->left - (((both + errors[-1]) * c->left_share) >> 5);
    default:
        return n->up -
               ((errors[-1] * c->mixed_shares[0] + errors[0] * c->mixed_shares[1] + errors[1] * c->mixed_shares[2] +
                 (n->up_up - n->up) * c->mixed_shares[3] + (n->up_left - n->left) * c->mixed_shares[4]) >>
                5);
    }
}

/* The mean of the guesses, from what they add up to with their weights. */
TIT_NUMBER_INLINE int32_t find_mean(const weighted_near *n, int32_t total, uint32_t weights) {
    total += (int32_t)(weights >> 1U) - 1;
    int32_t mean = (int32_t)(((int64_t)total * tit_weighted_inverses[weights - 1U]) >> TIT_INVERSE_BITS);
    if (((n->errors[0] ^ n->error_left) | (n->errors[0] ^ n->errors[-1])) <= 0) {
        int32_t least = (n->left < n->up) ? n->left : n->up;
        int32_t most = (n->left < n->up) ? n->up : n->left;
        least = (n->up_right < least) ? n->up_right : least;
        most = (n->up_right > most) ? n->up_right : most;
        mean = (mean > most) ? most : mean;
        mean = (mean < least) ? least : mean;
    }
    return mean;
}

/* What the weighted predictor says of a sample. */
typedef struct weighted_step {
    int32_t guesses[TIT_GUESSES];
    int32_t mean; /* in eighths, as the guesses are */
} weighted_step;

/* The same as tit_weighted_predict, where errors nearby are small. */
TIT_NUMBER_INLINE weighted_step weigh_plain(const tit_weighted *w, size_t x, const weighted_near *n) {
    const tit_guess_errors *above = w->sizes[1] + x;
    const tit_guess_errors *here = w->sizes[0] + x;
    weighted_step s;
    uint32_t weights[TIT_GUESSES];
    uint32_t whole = 0;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        const uint32_t sum =
            above[-1].size[i] + above[0].size[i] + above[1].size[i] + here[-1].size[i] + here[-2].size[i];
        weights[i] = tit_weight_for(sum, w->weights->most[i]);
        whole += weights[i];
        s.guesses[i] = make_guess(w->weights, n, i);
    }
    const uint32_t shift = 27U - (uint32_t)__builtin_clz(whole);
    uint32_t sum = 0;
    int32_t total = 0;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        const uint32_t weight = weights[i] >> shift;
        sum += weight;
        total += s.guesses[i] * (int32_t)weight;
    }
    s.mean = find_mean(n, total, sum);
    return s;
}

/* Notes how far off the guesses were. */
TIT_NUMBER_INLINE void learn_plain(const tit_weighted *w, size_t x, const weighted_step *s, int32_t exact) {
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        w->sizes[0][x].size[i] = (uint32_t)((size_of(s->guesses[i] - exact) + 3) >> TIT_WEIGHTED_BITS);
    }
}

/* What the row above and earlier channels say about the parts of the tree at each column. */
TIT_NUMBER_INLINE void judge_parts(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t earlier) {
    const tit_leaf_parts *p = r->parts;
    const uint32_t last = r->plane->width - 1U;
    const int32_t *up = row - r->plane->stride;
    const int32_t *up_up = (y > 1U) ? up - r->plane->stride : up;
    const int32_t *here[TIT_SET_BEFORE] = {NULL};
    const int32_t *over[TIT_SET_BEFORE] = {NULL};
    for (uint32_t k = 0; k < earlier; ++k) {
        here[k] = r->earlier[k]->data + (size_t)y * r->earlier[k]->stride;
        over[k] = here[k] - r->earlier[k]->stride;
    }
    const size_t row_place = p->rows[r->row_stretch].place;
    const tit_set_stretch *column = p->columns;
    for (uint32_t x = 0; x <= last; ++x) {
        above_parts *to = &r->above_parts[x];
        const int32_t v = up[x];
        size_t places[MOST_ABOVE] = {
            place_of(p->levels, TIT_SET_UP, v),
            place_of(p->levels, TIT_SET_UPPER_SLOPE, v - up_up[x]),
            place_of(p->levels, TIT_SET_UP_SLOPE, ((x > 0U) ? up[x - 1U] : v) - v),
            place_of(p->levels, TIT_SET_RIGHT_SLOPE, v - ((x < last) ? up[x + 1U] : v)),
        };
        uint32_t count = PLAIN_ABOVE;
        for (uint32_t k = 0; k < earlier; ++k) {
            const tit_set_axis axis = (tit_set_axis)(TIT_SET_BEFORE_VALUES + 2U * k);
            places[count++] = place_of(p->levels, axis, here[k][x]);
            places[count++] = place_of(p->levels, axis + 1, miss_before(here[k], over[k], x));
        }
        places[count++] = row_place;
        uint64_t allowed = UINT64_MAX;
        for (uint32_t i = 0; i < count; ++i) {
            allowed &= p->sets_of[places[i]];
            to->places[i] = (uint16_t)places[i];
        }
        if (column != NULL) {
            column += (x > column->last) ? 1U : 0U;
            allowed &= p->sets_of[column->place];
            to->places[count] = (uint16_t)column->place;
        }
        to->allowed = allowed;
    }
}

/* Finds the answer of the leaf that all these sets allow, and those above. */
TIT_NUMBER_INLINE uint32_t find_in_parts(const row_view *v, size_t x, const size_t *places, uint32_t count) {
    const above_parts *above = &v->above_parts[x];
    uint64_t allowed = above->allowed;
    for (uint32_t i = 0; i < count; ++i) {
        allowed &= v->sets[places[i]];
    }
    for (;;) { /* more than once only when a part has leaves for all levels, but none for them together */
        const uint32_t part = (uint32_t)__builtin_ctzll(allowed);
        const uint64_t *table = v->sets + v->parts->starts[part];
        uint64_t set = UINT64_MAX;
        for (uint32_t i = 0; i < count; ++i) {
            set &= table[places[i]];
        }
        for (uint32_t i = 0; i < v->above_count; ++i) {
            set &= table[above->places[i]];
        }
        if (set != 0U) {
            return v->parts->first_answers[part] + (uint32_t)__builtin_ctzll(set);
        }
        allowed &= allowed - 1U;
    }
}

/* Notes the errors for a sample of any size, after which the reader stops. */
static void learn_far(tit_weighted *w, size_t x, const int32_t *guesses, int32_t mean, int32_t sample) {
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        w->guesses[i] = guesses[i];
    }
    w->prediction = mean;
    tit_weighted_learn(w, (uint32_t)x, sample);
}

#define PART uint64_t
#define PART_WORDS 1U
#define WEIGHTED_STEP weighted_step
#define WEIGH weigh_plain
#define LEARN learn_plain
#define TARGET
#define ROWS(name) name##_plain
#include "read_set_words.h"
#include "read_set_rows.h"
#undef TARGET
#undef ROWS

static uint32_t read_one_plain(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_any_plain(r, y, row, 1U);
}

static uint32_t read_parts_plain(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_any_plain(r, y, row, 0U);
}

#undef WEIGHTED_STEP
#undef WEIGH
#undef LEARN

#if TIT_VECTORS
typedef struct weighted_lanes {
    __m128i guesses;
    int32_t mean;
} weighted_lanes;

TIT_AVX2 TIT_NUMBER_INLINE __m128i load_sizes(const tit_guess_errors *from) {
    return _mm_loadu_si128((const __m128i *)(const void *)from);
}

TIT_AVX2 TIT_NUMBER_INLINE uint32_t add_up(__m128i v) {
    const __m128i two = _mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2)));
    return (uint32_t)_mm_cvtsi128_si32(_mm_add_epi32(two, _mm_shuffle_epi32(two, _MM_SHUFFLE(2, 3, 0, 1))));
}

/* tit_weight_for for each guess. Sums of small errors are exact as floats, whose exponents tell their logarithms. */
TIT_AVX2 TIT_NUMBER_INLINE __m128i weights_for(__m128i errors, const uint32_t *most) {
    enum { FRACTION = 23, BIAS = 127, KEPT = 5 };
    const __m128 above = _mm_cvtepi32_ps(_mm_add_epi32(errors, _mm_set1_epi32(1)));
    const __m128i log = _mm_srli_epi32(_mm_castps_si128(above), FRACTION);
    const __m128i shift = _mm_max_epi32(_mm_sub_epi32(log, _mm_set1_epi32(BIAS + KEPT)), _mm_setzero_si128());
    const __m128i inverses = _mm_i32gather_epi32((const int *)(const void *)tit_weighted_inverses,
                                                 _mm_srlv_epi32(errors, shift), sizeof(uint32_t));
    const __m128i shares = _mm_mullo_epi32(_mm_loadu_si128((const __m128i *)(const void *)most), inverses);
    return _mm_add_epi32(_mm_srlv_epi32(shares, shift), _mm_set1_epi32(4));
}

/* The same as weigh_plain. */
TIT_AVX2 TIT_NUMBER_INLINE weighted_lanes weigh_lanes(const tit_weighted *w, size_t x, const weighted_near *n) {
    const tit_guess_errors *above = w->sizes[1] + x;
    const tit_guess_errors *here = w->sizes[0] + x;
    const __m128i over = _mm_add_epi32(_mm_add_epi32(load_sizes(above - 1), load_sizes(above)), load_sizes(above + 1));
    const __m128i errors = _mm_add_epi32(_mm_add_epi32(over, load_sizes(here - 2)), load_sizes(here - 1));
    __m128i weights = weights_for(errors, w->weights->most);
    const uint32_t shift = 27U - (uint32_t)__builtin_clz(add_up(weights));
    weights = _mm_srl_epi32(weights, _mm_cvtsi32_si128((int32_t)shift));
    weighted_lanes s;
    s.guesses = _mm_setr_epi32(make_guess(w->weights, n, 0U), make_guess(w->weights, n, 1U),
                               make_guess(w->weights, n, 2U), make_guess(w->weights, n, 3U));
    s.mean = find_mean(n, (int32_t)add_up(_mm_mullo_epi32(s.guesses, weights)), add_up(weights));
    return s;
}

TIT_AVX2 TIT_NUMBER_INLINE void learn_lanes(const tit_weighted *w, size_t x, const weighted_lanes *s, int32_t exact) {
    const __m128i off = _mm_abs_epi32(_mm_sub_epi32(s->guesses, _mm_set1_epi32(exact)));
    const __m128i sizes = _mm_srli_epi32(_mm_add_epi32(off, _mm_set1_epi32(3)), TIT_WEIGHTED_BITS);
    _mm_storeu_si128((__m128i *)(void *)&w->sizes[0][x], sizes);
}

#define WEIGHTED_STEP weighted_lanes
#define WEIGH weigh_lanes
#define LEARN learn_lanes
#define TARGET TIT_AVX2
#define ROWS(name) name##_avx2
#include "read_set_words.h"
#include "read_set_rows.h"
#undef TARGET
#undef ROWS
#undef PART
#undef PART_WORDS

TIT_AVX2 TIT_NUMBER_INLINE __m256i load_vector(const uint64_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

TIT_AVX2 TIT_NUMBER_INLINE void store_vector(uint64_t *to, __m256i set) {
    _mm256_storeu_si256((__m256i *)(void *)to, set);
}

TIT_AVX2 TIT_NUMBER_INLINE __m256i meet_vector(__m256i a, __m256i b) {
    return _mm256_and_si256(a, b);
}

TIT_AVX2 TIT_NUMBER_INLINE uint32_t find_vector(__m256i set) {
    const __m256i is_empty = _mm256_cmpeq_epi64(set, _mm256_setzero_si256());
    const uint32_t empty = (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(is_empty));
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(set), _mm256_extracti128_si256(set, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    return (uint32_t)__builtin_ctz(~empty) * 64U + (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
}

#define PART __m256i
#define PART_WORDS 4U
#define TARGET TIT_AVX2
#define ROWS(name) name##_vector
#include "read_set_rows.h"

TIT_AVX2 static uint32_t read_one_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_any_avx2(r, y, row, 1U);
}

TIT_AVX2 static uint32_t read_four_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_any_vector(r, y, row, 1U);
}

TIT_AVX2 static uint32_t read_parts_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_any_avx2(r, y, row, 0U);
}
#endif

static row_reader find_reader(const tit_set_reader *r) {
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        return (r->parts != NULL) ? read_parts_avx2 : (r->sets->words == 1U) ? read_one_avx2 : read_four_avx2;
    }
#endif
    return (r->parts != NULL) ? read_parts_plain : read_one_plain;
}

/* Whether the errors of the row above are small enough, and so what was made of the first samples of this one. */
static bool are_errors_small(const tit_weighted *w) {
    uint32_t outside = 0;
    for (uint32_t x = 0; x < w->width; ++x) {
        const uint32_t *sizes = w->sizes[1][x].size;
        outside |= (uint32_t)((uint32_t)w->errors[1][x] + (uint32_t)LARGEST_ERROR > 2U * LARGEST_ERROR);
        outside |= (uint32_t)((sizes[0] | sizes[1] | sizes[2] | sizes[3]) > (uint32_t)LARGEST_ERROR);
    }
    for (uint32_t x = 0; x < EDGE; ++x) {
        const uint32_t *sizes = w->sizes[0][x].size;
        outside |= (uint32_t)((uint32_t)w->errors[0][x] + (uint32_t)LARGEST_ERROR > 2U * LARGEST_ERROR);
        outside |= (uint32_t)((sizes[0] | sizes[1] | sizes[2] | sizes[3]) > (uint32_t)LARGEST_ERROR);
    }
    return outside == 0U;
}

uint32_t tit_set_reader_start(const tit_set_reader *r) {
    return (r->weighted != NULL) ? EDGE : 0U;
}

uint32_t tit_set_reader_row(tit_set_reader *r, uint32_t y, int32_t *row) {
    const tit_plane *p = r->plane;
    const uint32_t start = tit_set_reader_start(r);
    if (y == 0U || !is_small(row, start) || (r->weighted != NULL && !are_errors_small(r->weighted)) ||
        !is_small(row - p->stride, p->width) || (y > 1U && !is_small(row - 2U * p->stride, p->width))) {
        return start;
    }
    for (uint32_t k = 0; k < r->earlier_count; ++k) {
        const int32_t *here = r->earlier[k]->data + (size_t)y * r->earlier[k]->stride;
        if (!is_small(here, p->width) || !is_small(here - r->earlier[k]->stride, p->width)) {
            return start;
        }
    }
    while (y > r->rows[r->row_stretch].last) {
        r->row_stretch += 1U;
    }
    return r->read(r, y, row);
}

/* Makes tables for the leaves of a tree: small ones, if they do. */
static titellus_status open_tables(tit_guard *guard, const tit_read_tree *tree, uint32_t log_alphabet,
                                   tit_set_reader *r) {
    tit_questions *questions;
    titellus_status status = tit_questions_open(guard, tree, r->earlier_count, &questions);
    if (status != TITELLUS_OK || questions == NULL) {
        return status;
    }
    const uint32_t most_leaves = (TIT_VECTORS && tit_cpu_has_vectors()) ? 64U * TIT_SET_VECTOR : 64U;
    if (questions->leaves[0] <= most_leaves) {
        status = tit_leaf_sets_open(guard, questions, log_alphabet, &r->sets);
    }
    if (status == TITELLUS_OK && r->sets == NULL) {
        status = tit_leaf_parts_open(guard, questions, log_alphabet, &r->parts);
    }
    tit_questions_close(guard, questions);
    return status;
}

/* Makes room for what is known of a row before it is read. */
static bool open_above(tit_guard *guard, tit_set_reader *r) {
    const size_t width = r->plane->width;
    if (r->parts != NULL) {
        r->rows = r->parts->rows;
        r->predictors = r->parts->predictors;
        r->above_count = PLAIN_ABOVE + 2U * r->earlier_count + 1U + ((r->parts->columns != NULL) ? 1U : 0U);
        r->above_parts = tit_guard_alloc(guard, width, sizeof *r->above_parts);
        return r->above_parts != NULL;
    }
    r->rows = r->sets->rows;
    r->predictors = r->sets->predictors;
    r->above = tit_guard_alloc(guard, width * r->sets->words, sizeof *r->above);
    return r->above != NULL;
}

titellus_status tit_set_reader_open(tit_guard *guard, const tit_plane *plane, const tit_plane *const *earlier,
                                    uint32_t earlier_count, const tit_coding *coding, const tit_read_tree *tree,
                                    tit_symbols *symbols, tit_in *in, tit_weighted *weighted, tit_set_reader **reader) {
    const uint64_t samples = (uint64_t)plane->width * plane->height;
    *reader = NULL;
    if (plane->width <= 2U * EDGE || coding->quick_slots == NULL || samples < LEAST_SAMPLES ||
        samples / LEAST_NODE_SAMPLES < tree->count) {
        return TITELLUS_OK;
    }
    tit_set_reader *r = tit_guard_calloc(guard, 1U, sizeof *r);
    if (r == NULL) {
        return tit_guard_status(guard);
    }
    r->plane = plane;
    r->coding = coding;
    r->symbols = symbols;
    r->in = in;
    r->earlier_count = earlier_count;
    r->weighted = weighted;
    for (uint32_t k = 0; k < earlier_count; ++k) {
        r->earlier[k] = earlier[k];
    }
    const titellus_status status = open_tables(guard, tree, coding->codes.log_alphabet, r);
    if (status != TITELLUS_OK || (r->sets == NULL && r->parts == NULL) || !open_above(guard, r)) {
        tit_set_reader_close(guard, r);
        return (status != TITELLUS_OK) ? status : tit_guard_status(guard);
    }
    r->read = find_reader(r);
    *reader = r;
    return TITELLUS_OK;
}

void tit_set_reader_close(tit_guard *guard, tit_set_reader *reader) {
    if (reader != NULL) {
        tit_leaf_sets_close(guard, reader->sets);
        tit_leaf_parts_close(guard, reader->parts);
        tit_guard_free(guard, reader->above_parts);
        tit_guard_free(guard, reader->above);
        tit_guard_free(guard, reader);
    }
}
