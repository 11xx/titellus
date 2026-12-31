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

/* A way through a row above and the one to be read. */
typedef uint32_t (*row_reader)(tit_set_reader *r, uint32_t y, int32_t *row);

struct tit_set_reader {
    const tit_plane *plane;
    const tit_plane *earlier[TIT_SET_BEFORE];
    uint32_t earlier_count;
    const tit_coding *coding;
    tit_symbols *symbols;
    tit_in *in;
    tit_leaf_sets *sets;
    tit_weighted *weighted; /* or null when nothing is */
    uint64_t *above; /* a set for each column: what everything but the sample to the left allows */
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

/* Words from the start of the sets that this value stands for. */
TIT_NUMBER_INLINE size_t place_of(const tit_leaf_sets *s, tit_set_axis axis, ptrdiff_t value) {
    return s->levels[axis][value + REACH];
}

/* What is asked about an earlier channel at a column, whose neighbours are given. */
TIT_NUMBER_INLINE size_t place_before(const tit_leaf_sets *s, uint32_t channel, int32_t here, int32_t left, int32_t up,
                                      int32_t up_left) {
    const tit_set_axis axis = (tit_set_axis)(TIT_SET_BEFORE_VALUES + 2U * channel);
    return place_of(s, axis, here) + place_of(s, axis + 1, here - tit_gradient(left, up, up_left));
}

/* What the loop over a row needs, held where the compiler sees that nothing in the loop changes it. */
typedef struct row_view {
    const tit_leaf_sets *tables;
    const uint64_t *sets;
    const uint64_t *above;
    const int32_t *up;
    const int32_t *up_up;
    int32_t *row;
    size_t width;
    tit_packed_codes codes;
    const tit_weighted *weighted;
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
    bool is_simple; /* only the first six predictors */
    bool copies;
    bool is_weighted;
} row_kind;

static inline row_view open_view(const tit_set_reader *r, uint32_t y, int32_t *row) {
    const int32_t *up = row - r->plane->stride;
    return (row_view){
        .tables = r->sets,
        .sets = r->sets->sets,
        .above = r->above,
        .up = up,
        .up_up = (y > 1U) ? up - r->plane->stride : up,
        .row = row,
        .width = r->plane->width,
        .codes = tit_packed_codes_of(r->coding),
        .weighted = r->weighted,
        .symbols = r->symbols,
    };
}

/* What the weighted predictor says of a sample. */
typedef struct weighted_step {
    int32_t guesses[TIT_GUESSES];
    int32_t mean; /* in eighths, as the guesses are */
} weighted_step;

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

/* The same as tit_weighted_predict, for a sample away from the ends of its row whose neighbours have small errors. */
TIT_NUMBER_INLINE weighted_step weigh(const tit_weighted *w, size_t x, const int32_t *row, const int32_t *over,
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
TIT_NUMBER_INLINE bool learn(const tit_weighted *w, size_t x, const weighted_step *s, int32_t sample) {
    const int32_t exact = sample * 8;
    const int32_t error = s->mean - exact;
    w->errors[0][x] = error;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        w->sizes[0][x].size[i] = (uint32_t)((size_of(s->guesses[i] - exact) + 3) >> TIT_WEIGHTED_BITS);
    }
    return size_of(error) <= LARGEST_ERROR;
}

#define PART uint64_t
#define PART_WORDS 1U
#define TARGET
#define ROWS(name) name##_plain
#include "read_set_words.h"
#include "read_set_rows.h"
#undef TARGET
#undef ROWS

static uint32_t read_one_plain(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_plain(r, y, row, 1U);
}

static uint32_t read_four_plain(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_plain(r, y, row, 4U);
}

static uint32_t read_many_plain(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_plain(r, y, row, r->sets->words);
}

#if TIT_X86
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

TIT_AVX2 TIT_NUMBER_INLINE uint32_t find_vector(const __m256i *set, uint32_t parts) {
    uint32_t empty = 0;
    __m256i any = _mm256_setzero_si256();
    for (uint32_t i = 0; i < parts; ++i) {
        const __m256i is_empty = _mm256_cmpeq_epi64(set[i], _mm256_setzero_si256());
        empty |= (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(is_empty)) << (4U * i);
        any = _mm256_or_si256(any, set[i]);
    }
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(any), _mm256_extracti128_si256(any, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    const uint32_t bit = (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
    return (uint32_t)__builtin_ctz(~empty) * 64U + bit;
}

#define PART __m256i
#define PART_WORDS 4U
#define TARGET TIT_AVX2
#define ROWS(name) name##_vector
#include "read_set_rows.h"

TIT_AVX2 static uint32_t read_one_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_avx2(r, y, row, 1U);
}

TIT_AVX2 static uint32_t read_four_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_vector(r, y, row, 1U);
}

TIT_AVX2 static uint32_t read_many_avx2(tit_set_reader *r, uint32_t y, int32_t *row) {
    return read_parts_vector(r, y, row, r->sets->words / 4U);
}
#endif

static row_reader find_reader(uint32_t words) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return (words == 1U) ? read_one_avx2 : (words == 4U) ? read_four_avx2 : read_many_avx2;
    }
#endif
    return (words == 1U) ? read_one_plain : (words == 4U) ? read_four_plain : read_many_plain;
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
    while (y > r->sets->rows[r->row_stretch].last) {
        r->row_stretch += 1U;
    }
    return r->read(r, y, row);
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
    const titellus_status status = tit_leaf_sets_open(guard, tree, earlier_count, coding->codes.log_alphabet, &sets);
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
        r->read = find_reader(sets->words);
        r->above = tit_guard_alloc(guard, (size_t)plane->width * sets->words, sizeof *r->above);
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
