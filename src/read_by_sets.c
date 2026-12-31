#include "read_by_sets.h"

#include "cpu.h"
#include "read_number.h"

#if TIT_X86
#include <immintrin.h>
#endif

enum {
    REACH = TIT_SET_REACH,
    SAMPLE = TIT_SET_SAMPLE,
    LARGEST_ERROR = 1 << 20, /* of the weighted predictor, so that its sums fit into 32 bits */
    EDGE = 2, /* columns at both ends of a row where the weighted predictor lacks neighbours */
    LEAST_SAMPLES = 1024, /* of a plane that is worth making tables for */
    GUESSES = 16,
    SIMPLE = (1 << (TIT_PREDICT_GRADIENT + 1)) - 1, /* the first six predictors */
};

typedef uint32_t (*row_reader)(tit_set_reader *r, int32_t *row);

struct tit_set_reader {
    const tit_plane *plane;
    const tit_plane *earlier[TIT_SET_BEFORE];
    uint32_t earlier_count;
    const tit_coding *coding;
    tit_symbols *symbols;
    tit_in *in;
    tit_leaf_sets *sets;
    tit_weighted *weighted; /* or null when nothing is */
    tit_leaf_set *above; /* for each column, what everything but the sample to the left allows */
    row_reader read;
    uint32_t row_stretch;
};

static bool is_small(const int32_t *row, uint32_t width) {
    uint32_t outside = 0;
    for (uint32_t x = 0; x < width; ++x) {
        outside |= (uint32_t)((uint32_t)row[x] + (uint32_t)SAMPLE > 2U * SAMPLE);
    }
    return outside == 0U;
}

/* Turns a value into the place of its sets. */
TIT_NUMBER_INLINE const uint16_t *middle(const uint16_t *levels) {
    return levels + REACH;
}

TIT_NUMBER_INLINE const uint64_t *set_at(const tit_leaf_set *sets, uint32_t place) {
    return (const uint64_t *)(const void *)((const uint8_t *)sets + place);
}

/* Goes through a row for a pair of values that are differences of samples known before. */
TIT_NUMBER_INLINE void meet_pair(const tit_leaf_sets *s, uint32_t pair, uint32_t words, tit_leaf_set *above, uint32_t x,
                                 uint32_t place) {
    const uint64_t *set = set_at(s->pairs[pair], place);
    for (uint32_t w = 0; w < words; ++w) {
        above[x].of[w] &= set[w];
    }
}

/* Puts together what the row above and earlier channels allow. */
TIT_NUMBER_INLINE void judge_above(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t words) {
    const tit_leaf_sets *s = r->sets;
    const uint32_t width = r->plane->width;
    const size_t stride = r->plane->stride;
    const int32_t *up = row - stride;
    const int32_t *up_up = (y > 1U) ? up - stride : up;
    tit_leaf_set *above = r->above;
    while (y > s->rows[r->row_stretch].last) {
        r->row_stretch += 1U;
    }
    const tit_leaf_set *start = &s->rows[r->row_stretch].set;
    if (s->columns == NULL) {
        for (uint32_t x = 0; x < width; ++x) {
            for (uint32_t w = 0; w < words; ++w) {
                above[x].of[w] = start->of[w];
            }
        }
    } else {
        const tit_set_stretch *column = s->columns;
        for (uint32_t x = 0; x < width; ++x) {
            column += (x > column->last) ? 1U : 0U;
            for (uint32_t w = 0; w < words; ++w) {
                above[x].of[w] = start->of[w] & column->set.of[w];
            }
        }
    }
    if (s->uses[3]) {
        const uint16_t *values = middle(s->levels[TIT_SET_UP]);
        const uint16_t *slopes = middle(s->levels[TIT_SET_UPPER_SLOPE]);
        for (uint32_t x = 0; x < width; ++x) {
            meet_pair(s, 3U, words, above, x, (uint32_t)values[up[x]] + slopes[up[x] - up_up[x]]);
        }
    }
    if (s->uses[4]) {
        const uint16_t *left = middle(s->levels[TIT_SET_UP_SLOPE]);
        const uint16_t *right = middle(s->levels[TIT_SET_RIGHT_SLOPE]);
        const uint32_t last = width - 1U;
        meet_pair(s, 4U, words, above, 0U, (uint32_t)left[0] + right[up[0] - up[(last > 0U) ? 1U : 0U]]);
        for (uint32_t x = 1; x < last; ++x) {
            meet_pair(s, 4U, words, above, x, (uint32_t)left[up[x - 1U] - up[x]] + right[up[x] - up[x + 1U]]);
        }
        if (last > 0U) {
            meet_pair(s, 4U, words, above, last, (uint32_t)left[up[last - 1U] - up[last]] + right[0]);
        }
    }
    for (uint32_t k = 0; k < s->earlier; ++k) {
        const uint32_t pair = 5U + k;
        if (!s->uses[pair]) {
            continue;
        }
        const uint16_t *values = middle(s->levels[TIT_SET_BEFORE_VALUES + 2U * k]);
        const uint16_t *misses = middle(s->levels[TIT_SET_BEFORE_VALUES + 2U * k + 1U]);
        if (k >= r->earlier_count) {
            for (uint32_t x = 0; x < width; ++x) {
                meet_pair(s, pair, words, above, x, (uint32_t)values[0] + misses[0]);
            }
            continue;
        }
        const tit_plane *p = r->earlier[k];
        const int32_t *here = p->data + (size_t)y * p->stride;
        const int32_t *over = here - p->stride;
        meet_pair(s, pair, words, above, 0U, (uint32_t)values[here[0]] + misses[here[0] - tit_gradient(0, over[0], 0)]);
        for (uint32_t x = 1; x < width; ++x) {
            const int32_t miss = here[x] - tit_gradient(here[x - 1U], over[x], over[x - 1U]);
            meet_pair(s, pair, words, above, x, (uint32_t)values[here[x]] + misses[miss]);
        }
    }
}

#if TIT_X86
/* The place of the only bit in a set. */
TIT_AVX2 TIT_NUMBER_INLINE uint32_t only_bit(__m256i set) {
    const uint32_t empty =
        (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpeq_epi64(set, _mm256_setzero_si256())));
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(set), _mm256_extracti128_si256(set, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    return (uint32_t)__builtin_ctz(~empty) * 64U + (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
}

TIT_AVX2 TIT_NUMBER_INLINE __m256i load_set(const uint64_t *set) {
    return _mm256_loadu_si256((const __m256i *)(const void *)set);
}
#endif

/* Finds the leaf that all sets have in common. */
TIT_NUMBER_INLINE uint32_t find_leaf_plainly(const uint64_t *const sets[4], uint32_t words) {
    if (words == 1U) {
        return (uint32_t)__builtin_ctzll((sets[0][0] & sets[1][0] & sets[2][0] & sets[3][0]) | UINT64_C(1) << 63U);
    }
    uint32_t leaf = 0;
    for (uint32_t w = 0; w < words; ++w) {
        const uint64_t part = sets[0][w] & sets[1][w] & sets[2][w] & sets[3][w];
        leaf = (part != 0U) ? w * 64U + (uint32_t)__builtin_ctzll(part) : leaf;
    }
    return leaf;
}

/* What the weighted predictor says of a sample. */
typedef struct weighted_step {
    int32_t guesses[TIT_GUESSES];
    int32_t mean; /* in eighths, as the guesses are */
} weighted_step;

TIT_NUMBER_INLINE int32_t size_of(int32_t v) {
    return (v < 0) ? -v : v;
}

TIT_NUMBER_INLINE int32_t larger_error(int32_t a, int32_t b) {
    return (size_of(b) > size_of(a)) ? b : a;
}

/* The largest error nearby of a sample away from the ends of its row, kept within what tables hold. */
TIT_NUMBER_INLINE int32_t find_error(const tit_weighted *w, uint32_t x) {
    const int32_t *up = w->errors[1] + x;
    const int32_t above = larger_error(larger_error(up[0], up[-1]), up[1]);
    int32_t error = larger_error(w->errors[0][x - 1U], above);
    error = (error < -REACH) ? -REACH : error;
    return (error > REACH) ? REACH : error;
}

/* The same as tit_weighted_predict, for a sample away from the ends of its row whose neighbours have small errors. */
TIT_NUMBER_INLINE weighted_step weigh(const tit_weighted *w, uint32_t x, const int32_t *row, const int32_t *over,
                                      int32_t up_up) {
    const tit_weights *c = w->weights;
    const int32_t left = row[x - 1U] * 8;
    const int32_t up = over[x] * 8;
    const int32_t up_left = over[x - 1U] * 8;
    const int32_t up_right = over[x + 1U] * 8;
    const int32_t *errors = w->errors[1] + x;
    const int32_t error_left = w->errors[0][x - 1U];
    const int32_t both = errors[0] + error_left;
    weighted_step s;
    s.guesses[0] = left + up_right - up;
    s.guesses[1] = up - (((both + errors[1]) * c->up_share) >> 5);
    s.guesses[2] = left - (((both + errors[-1]) * c->left_share) >> 5);
    s.guesses[3] =
        up - ((errors[-1] * c->mixed_shares[0] + errors[0] * c->mixed_shares[1] + errors[1] * c->mixed_shares[2] +
               (up_up * 8 - up) * c->mixed_shares[3] + (up_left - left) * c->mixed_shares[4]) >>
              5);
    const tit_guess_errors *above = w->sizes[1] + x;
    const tit_guess_errors *here = w->sizes[0] + x;
    uint32_t weights[TIT_GUESSES];
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        const uint32_t sum =
            above[-1].size[i] + above[0].size[i] + above[1].size[i] + here[-1].size[i] + here[-2].size[i];
        weights[i] = tit_weight_for(sum, c->most[i]);
    }
    const uint32_t whole = weights[0] + weights[1] + weights[2] + weights[3];
    const uint32_t shift = 27U - (uint32_t)__builtin_clz(whole);
    uint32_t sum = 0;
    int32_t total = -1;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        const uint32_t weight = weights[i] >> shift;
        sum += weight;
        total += s.guesses[i] * (int32_t)weight;
    }
    total += (int32_t)(sum >> 1U);
    s.mean = (int32_t)(((int64_t)total * tit_weighted_inverses[sum - 1U]) >> TIT_INVERSE_BITS);
    if (((errors[0] ^ error_left) | (errors[0] ^ errors[-1])) <= 0) {
        int32_t least = (left < up) ? left : up;
        int32_t most = (left < up) ? up : left;
        least = (up_right < least) ? up_right : least;
        most = (up_right > most) ? up_right : most;
        s.mean = (s.mean > most) ? most : s.mean;
        s.mean = (s.mean < least) ? least : s.mean;
    }
    return s;
}

/* Notes how far off the guesses were. False when an error is so large that the next step might overflow. */
TIT_NUMBER_INLINE bool learn(const tit_weighted *w, uint32_t x, const weighted_step *s, int32_t sample) {
    const int32_t exact = sample * 8;
    const int32_t error = s->mean - exact;
    w->errors[0][x] = error;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        w->sizes[0][x].size[i] = (uint32_t)((size_of(s->guesses[i] - exact) + 3) >> TIT_WEIGHTED_BITS);
    }
    return size_of(error) <= LARGEST_ERROR;
}

#define READ_ROW_BODY(FIND)                                                                                            \
    const tit_leaf_sets *s = r->sets;                                                                                  \
    const uint32_t width = r->plane->width;                                                                            \
    const uint32_t end = is_weighted ? width - EDGE : width;                                                           \
    const int32_t *up = row - r->plane->stride;                                                                        \
    const uint16_t *lefts = middle(s->levels[TIT_SET_LEFT]);                                                           \
    const uint16_t *outers = middle(s->levels[TIT_SET_OUTER_SLOPE]);                                                   \
    const uint16_t *gradients = middle(s->levels[TIT_SET_GRADIENT]);                                                   \
    const uint16_t *slopes = middle(s->levels[TIT_SET_LEFT_SLOPE]);                                                    \
    const uint16_t *misses = middle(s->levels[TIT_SET_LEFT_LESS_GUESS]);                                               \
    const uint16_t *errors = middle(s->levels[TIT_SET_WEIGHTED_ERROR]);                                                \
    tit_symbols *symbols = r->symbols;                                                                                 \
    tit_in in = *r->in;                                                                                                \
    uint32_t state = symbols->state;                                                                                   \
    int32_t guesses[GUESSES] = {0};                                                                                    \
    uint32_t x = is_weighted ? EDGE : 0U;                                                                              \
    int32_t left = is_weighted ? row[EDGE - 1] : up[0];                                                                \
    int32_t before = is_weighted ? row[EDGE - 2] : left; /* the one to the left of that */                             \
    int32_t up_left = is_weighted ? up[EDGE - 1] : left;                                                               \
    int32_t guess =                                                                                                    \
        is_weighted ? before + up_left - up[EDGE - 2] : 0; /* of the gradient, for the sample to the left */           \
    while (x < end) {                                                                                                  \
        const int32_t over = up[x];                                                                                    \
        const int32_t slope = left - up_left;                                                                          \
        const int32_t gradient = slope + over;                                                                         \
        const uint64_t *const sets[4] = {                                                                              \
            r->above[x].of,                                                                                            \
            set_at(s->pairs[0], (uint32_t)lefts[left] + outers[left - before]),                                        \
            set_at(s->pairs[1], (uint32_t)gradients[gradient] + slopes[slope]),                                        \
            set_at(s->pairs[2],                                                                                        \
                   (uint32_t)misses[left - guess] + (is_weighted ? errors[find_error(r->weighted, x)] : 0U)),          \
        };                                                                                                             \
        const tit_leaf_answer *leaf = &s->answers[FIND];                                                               \
        const int32_t low = (left < over) ? left : over;                                                               \
        const int32_t high = (left < over) ? over : left;                                                              \
        const int32_t capped = (gradient > high) ? high : gradient;                                                    \
        const int32_t down = over - up_left;                                                                           \
        guesses[TIT_PREDICT_LEFT] = left;                                                                              \
        guesses[TIT_PREDICT_UP] = over;                                                                                \
        guesses[TIT_PREDICT_MEAN] = (left + over) / 2;                                                                 \
        guesses[TIT_PREDICT_SELECT] = (((down < 0) ? -down : down) < ((slope < 0) ? -slope : slope)) ? left : over;    \
        guesses[TIT_PREDICT_GRADIENT] = (capped < low) ? low : capped;                                                 \
        if (!is_simple) {                                                                                              \
            const int32_t right = (x + 1U < width) ? up[x + 1U] : over;                                                \
            const int32_t far = (x + 2U < width) ? up[x + 2U] : right;                                                 \
            guesses[TIT_PREDICT_UPPER_RIGHT] = right;                                                                  \
            guesses[TIT_PREDICT_UPPER_LEFT] = up_left;                                                                 \
            guesses[TIT_PREDICT_LEFT_LEFT] = before;                                                                   \
            guesses[TIT_PREDICT_MEAN_LEFT_UPPER_LEFT] = (left + up_left) / 2;                                          \
            guesses[TIT_PREDICT_MEAN_UPPER_LEFT_UP] = (up_left + over) / 2;                                            \
            guesses[TIT_PREDICT_MEAN_UP_UPPER_RIGHT] = (over + right) / 2;                                             \
            guesses[TIT_PREDICT_WIDE] = (6 * over - 2 * up_up[x] + 7 * left + before + far + 3 * right + 8) / 16;      \
        }                                                                                                              \
        weighted_step step = {{0}, 0};                                                                                 \
        if (is_weighted) {                                                                                             \
            step = weigh(r->weighted, x, row, up, up_up[x]);                                                           \
            guesses[TIT_PREDICT_WEIGHTED] = (step.mean + 3) >> TIT_WEIGHTED_BITS;                                      \
        }                                                                                                              \
        uint32_t value;                                                                                                \
        if (copies && symbols->copy_left > 0U) {                                                                       \
            value = tit_symbols_copy(symbols);                                                                         \
        } else if (tit_next_number(r->coding, leaf->first, &state, &in, &value)) {                                     \
            if (copies) {                                                                                              \
                tit_symbols_put(symbols, value);                                                                       \
            }                                                                                                          \
        } else {                                                                                                       \
            tit_start_copy(symbols, value, &state, &in);                                                               \
            value = tit_symbols_copy(symbols);                                                                         \
        }                                                                                                              \
        const int32_t sample =                                                                                         \
            tit_wrap_add(guesses[leaf->predictor], tit_wrap_add(leaf->offset, tit_unpack_signed(value)));              \
        row[x] = sample;                                                                                               \
        bool goes_on = (uint32_t)sample + (uint32_t)SAMPLE <= 2U * SAMPLE;                                             \
        if (is_weighted) {                                                                                             \
            goes_on = learn(r->weighted, x, &step, sample) && goes_on;                                                 \
        }                                                                                                              \
        before = (x > 0U) ? left : sample;                                                                             \
        left = sample;                                                                                                 \
        up_left = over;                                                                                                \
        guess = gradient;                                                                                              \
        x += 1U;                                                                                                       \
        if (__builtin_expect(!goes_on, 0)) {                                                                           \
            break;                                                                                                     \
        }                                                                                                              \
    }                                                                                                                  \
    *r->in = in;                                                                                                       \
    symbols->state = state;                                                                                            \
    return x;

TIT_NUMBER_INLINE uint32_t read_row(tit_set_reader *r, int32_t *row, const int32_t *up_up, uint32_t words,
                                    bool is_simple, bool copies,
                                    bool is_weighted){READ_ROW_BODY(find_leaf_plainly(sets, words))}

#if TIT_X86
TIT_AVX2 TIT_NUMBER_INLINE uint32_t read_row_avx2(tit_set_reader *r, int32_t *row, const int32_t *up_up, bool is_simple,
                                                  bool copies, bool is_weighted) {
    READ_ROW_BODY(only_bit(_mm256_and_si256(_mm256_and_si256(load_set(sets[0]), load_set(sets[3])),
                                            _mm256_and_si256(load_set(sets[1]), load_set(sets[2])))))
}
#endif

static uint32_t read_plainly(tit_set_reader *r, uint32_t y, int32_t *row) {
    const int32_t *up_up = row - ((y > 1U) ? 2U : 1U) * r->plane->stride;
    judge_above(r, y, row, r->sets->words);
    return read_row(r, row, up_up, r->sets->words, false, true, r->weighted != NULL);
}

#if TIT_X86
TIT_AVX2 static uint32_t read_narrow_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    const int32_t *up_up = row - ((y > 1U) ? 2U : 1U) * r->plane->stride;
    judge_above(r, y, row, 1U);
    if (r->weighted != NULL) {
        return r->symbols->codes->copies ? read_row(r, row, up_up, 1U, false, true, true)
                                         : read_row(r, row, up_up, 1U, false, false, true);
    }
    return ((r->sets->predictors & ~(uint32_t)SIMPLE) == 0U && !r->symbols->codes->copies)
               ? read_row(r, row, up_up, 1U, true, false, false)
               : read_row(r, row, up_up, 1U, false, true, false);
}

TIT_AVX2 static uint32_t read_wide_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    const int32_t *up_up = row - ((y > 1U) ? 2U : 1U) * r->plane->stride;
    judge_above(r, y, row, TIT_SET_WORDS);
    if (r->weighted != NULL) {
        return r->symbols->codes->copies ? read_row_avx2(r, row, up_up, false, true, true)
                                         : read_row_avx2(r, row, up_up, false, false, true);
    }
    return ((r->sets->predictors & ~(uint32_t)SIMPLE) == 0U && !r->symbols->codes->copies)
               ? read_row_avx2(r, row, up_up, true, false, false)
               : read_row_avx2(r, row, up_up, false, true, false);
}
#endif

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
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return (r->sets->words == 1U) ? read_narrow_avx2(r, y, row) : read_wide_avx2(r, y, row);
    }
#endif
    return read_plainly(r, y, row);
}

titellus_status tit_set_reader_open(tit_guard *guard, const tit_plane *plane, const tit_plane *const *earlier,
                                    uint32_t earlier_count, const tit_coding *coding, const tit_read_tree *tree,
                                    tit_symbols *symbols, tit_in *in, tit_weighted *weighted, tit_set_reader **reader) {
    *reader = NULL;
    if (plane->width <= 2U * EDGE || coding->quick_slots == NULL ||
        (uint64_t)plane->width * plane->height < LEAST_SAMPLES) {
        return TITELLUS_OK;
    }
    tit_leaf_sets *sets;
    const titellus_status status = tit_leaf_sets_open(guard, tree, coding->codes.log_alphabet, &sets);
    if (status != TITELLUS_OK || sets == NULL) {
        return status;
    }
    tit_set_reader *r = tit_guard_calloc(guard, 1U, sizeof *r);
    if (r != NULL) {
        *r = (tit_set_reader){.plane = plane,
                              .coding = coding,
                              .symbols = symbols,
                              .in = in,
                              .sets = sets,
                              .earlier_count = earlier_count,
                              .weighted = weighted};
        for (uint32_t k = 0; k < earlier_count; ++k) {
            r->earlier[k] = earlier[k];
        }
        r->above = tit_guard_alloc(guard, plane->width, sizeof *r->above);
    }
    if (r == NULL || r->above == NULL) {
        tit_guard_free(guard, r);
        tit_leaf_sets_close(guard, sets);
        return tit_guard_status(guard);
    }
    *reader = r;
    return TITELLUS_OK;
}

void tit_set_reader_close(tit_guard *guard, tit_set_reader *reader) {
    if (reader != NULL) {
        tit_leaf_sets_close(guard, reader->sets);
        tit_guard_free(guard, reader->above);
        tit_guard_free(guard, reader);
    }
}
