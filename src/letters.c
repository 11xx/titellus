#include "letters.h"

#include <stdatomic.h>

#include "copies.h"
#include "cpu.h"
#include "logarithm.h"
#include "memory.h"
#include "neighbours.h"
#include "numbers.h"

enum {
    GUESSES = 3,
    SAMPLED = 3, /* one in this many rows is counted before the ways are chosen */
    EVEN = TIT_PIXEL_KINDS - 1, /* the kind of a pixel with nothing but ground around it */
};

/* What a pixel can be written as: itself, or its change from the pixel to the left or the one above. */
static const uint8_t guess_predictors[GUESSES] = {TIT_PREDICT_ZERO, TIT_PREDICT_LEFT, TIT_PREDICT_UP};

typedef struct guess_counts {
    uint32_t of[TIT_MAX_CLASSES * TIT_PIXEL_KINDS][GUESSES][TIT_FIRST_LENGTH];
} guess_counts;

/* The pixels of a group, row by row without gaps, in memory of their own. */
typedef struct group_pixels {
    uint32_t width;
    uint32_t height;
    uint8_t *kinds; /* of each pixel, counted over all classes */
} group_pixels;

typedef struct coder {
    const tit_letters *letters;
    uint32_t columns; /* of groups */
    uint32_t count;
    group_pixels *pixels;
    uint32_t sums; /* so many of all that is counted */
    guess_counts *guesses;
    uint8_t predictors[TIT_MAX_CLASSES * TIT_PIXEL_KINDS];
    tit_token_costs costs[TIT_MAX_CLASSES * TIT_PIXEL_KINDS];
    tit_symbols *groups;
    tit_counts *counts;
    _Atomic uint32_t copied[TIT_MAX_CLASSES]; /* a bit for each kind of pixel that copies hold */
    _Atomic bool failed;
} coder;

/* Finds the kinds of the pixels between the first and the last one of a row that has one above. */
static inline __attribute__((always_inline)) void find_inner_kinds(const tit_pixel_row *r, uint16_t start,
                                                                   uint8_t *restrict kinds) {
    const uint16_t *restrict left = r->here;
    const uint16_t *restrict up = r->above + 1;
    const uint16_t *restrict up_left = r->above;
    const uint16_t *restrict up_right = r->above + 2;
    for (uint32_t i = 0; i + 2U < r->width; ++i) {
        const uint16_t bits =
            (uint16_t)((left[i] == up_left[i] ? 1U : 0U) | (up_left[i] == up[i] ? 2U : 0U) |
                       (up[i] == up_right[i] ? 4U : 0U) | (left[i] == start ? 8U : 0U) | (up[i] == start ? 16U : 0U));
        kinds[i + 1U] = (uint8_t)bits;
    }
}

#if TIT_X86
TIT_AVX2 static void find_inner_kinds_avx2(const tit_pixel_row *r, uint16_t start, uint8_t *kinds) {
    find_inner_kinds(r, start, kinds);
}
#endif

/* The kinds of a row's pixels within their class. */
static void find_kinds(const tit_pixel_row *r, uint32_t start, uint8_t *kinds) {
    if (r->above == NULL || r->width < 3U) {
        for (uint32_t x = 0; x < r->width; ++x) {
            const tit_neighbours n = tit_look_around(r, x);
            kinds[x] = (uint8_t)tit_pixel_kind(n.left, n.up, n.up_left, n.up_right, start);
        }
        return;
    }
    for (uint32_t x = 0; x < r->width; x += r->width - 1U) {
        const tit_neighbours n = tit_look_around(r, x);
        kinds[x] = (uint8_t)tit_pixel_kind(n.left, n.up, n.up_left, n.up_right, start);
    }
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        find_inner_kinds_avx2(r, (uint16_t)start, kinds);
        return;
    }
#endif
    find_inner_kinds(r, (uint16_t)start, kinds);
}

static tit_pixel_row find_row(const coder *c, uint32_t index, uint32_t y) {
    const tit_frame *f = &c->letters->frame;
    const uint32_t x0 = index % c->columns * f->group_dim;
    const uint32_t y0 = index / c->columns * f->group_dim;
    const uint16_t *here = c->letters->places + (size_t)(y0 + y) * f->width + x0;
    return (tit_pixel_row){
        .here = here,
        .above = (y > 0U) ? here - f->width : NULL,
        .width = c->pixels[index].width,
    };
}

static uint32_t class_of_row(const coder *c, uint32_t index, uint32_t y) {
    const uint32_t row = index / c->columns * c->letters->frame.group_dim + y;
    uint32_t i = 0;
    while (c->letters->classes > 1U && c->letters->stretches[i].end <= row) {
        i += 1U;
    }
    return (c->letters->classes > 1U) ? c->letters->stretches[i].pixel_class : 0U;
}

/* Finds the kinds of a group's pixels, and counts in some of its rows what each way to write them would give. */
static void read_group(void *context, uint32_t worker, uint32_t index) {
    coder *c = context;
    const uint32_t sum = tit_pool_sum_of(c->sums, c->count, worker, index);
    const tit_frame *f = &c->letters->frame;
    const uint32_t x0 = index % c->columns * f->group_dim;
    const uint32_t y0 = index / c->columns * f->group_dim;
    group_pixels *g = &c->pixels[index];
    g->width = (f->width - x0 < f->group_dim) ? f->width - x0 : f->group_dim;
    g->height = (f->height - y0 < f->group_dim) ? f->height - y0 : f->group_dim;
    g->kinds = tit_new((size_t)g->width * g->height);
    if (g->kinds == NULL) {
        atomic_store(&c->failed, true);
        return;
    }
    for (uint32_t y = 0; y < g->height; ++y) {
        const tit_pixel_row row = find_row(c, index, y);
        uint8_t *kinds = g->kinds + (size_t)y * g->width;
        const uint32_t pixel_class = class_of_row(c, index, y);
        const uint32_t start = c->letters->starts[pixel_class];
        find_kinds(&row, start, kinds);
        uint32_t (*all)[GUESSES][TIT_FIRST_LENGTH] = &c->guesses[sum].of[pixel_class * TIT_PIXEL_KINDS];
        uint32_t even = 0; /* the most common case, and the same for all guesses */
        for (uint32_t x = 0; y % SAMPLED == 1U && x < row.width; ++x) {
            if (kinds[x] == EVEN && row.here[x] == start) {
                even += 1U;
                continue;
            }
            const tit_neighbours n = tit_look_around(&row, x);
            uint32_t (*counts)[TIT_FIRST_LENGTH] = all[kinds[x]];
            const uint32_t from[GUESSES] = {start, n.left, n.up};
            for (uint32_t i = 0; i < GUESSES; ++i) {
                const uint32_t value = tit_pack_signed((int32_t)row.here[x] - (int32_t)from[i]);
                counts[i][tit_tokenize(tit_indexed_config, value).token] += 1U;
            }
        }
        for (uint32_t i = 0; i < GUESSES; ++i) {
            all[EVEN][i][0] += even;
        }
        for (uint32_t x = 0; pixel_class > 0U && x < row.width; ++x) {
            kinds[x] = (uint8_t)(kinds[x] + pixel_class * TIT_PIXEL_KINDS);
        }
    }
}

static uint32_t extra_bits(uint32_t token) {
    const uint32_t whole = 1U << tit_indexed_config.split;
    const uint32_t kept = (uint32_t)tit_indexed_config.msb + tit_indexed_config.lsb;
    return (token < whole) ? 0U : tit_indexed_config.split - kept + ((token - whole) >> kept);
}

/* Chooses for each kind the way that takes the fewest bits, and notes what its tokens then cost. */
static void choose_guesses(coder *c) {
    const uint32_t all = c->letters->classes * TIT_PIXEL_KINDS;
    guess_counts *sum = &c->guesses[0];
    for (uint32_t i = GUESSES * all; i < c->sums * GUESSES * all; ++i) {
        const uint32_t *from = c->guesses[i / (GUESSES * all)].of[i / GUESSES % all][i % GUESSES];
        uint32_t *to = sum->of[i / GUESSES % all][i % GUESSES];
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            to[t] += from[t];
        }
    }
    for (uint32_t kind = 0; kind < all; ++kind) {
        float least = 0.0F;
        uint32_t best = 0;
        for (uint32_t i = 0; i < GUESSES; ++i) {
            const uint32_t *counts = sum->of[kind][i];
            uint32_t raw = 0;
            for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
                raw += counts[t] * extra_bits(t);
            }
            const float bits = tit_counts_cost(counts, TIT_FIRST_LENGTH) + (float)raw;
            if (i == 0U || bits < least) {
                least = bits;
                best = i;
            }
        }
        c->predictors[kind] = guess_predictors[best];
        const uint32_t *counts = sum->of[kind][best];
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIT_FIRST_LENGTH; ++t) {
            total += counts[t];
        }
        const float log_total = tit_log2(total + 1U);
        for (uint32_t t = 0; total > 0U && t < TIT_FIRST_LENGTH; ++t) {
            const float bits = log_total - ((counts[t] > 0U) ? tit_log2(counts[t]) : 0.0F) + (float)extra_bits(t);
            c->costs[kind][t] = (uint16_t)(bits * (float)TIT_COST_BIT);
        }
    }
}

/* Copied numbers are added to a guess as all others are, so the kinds of their pixels need the right one. */
static void note_copied(coder *c, const bool *copied) {
    for (uint32_t i = 0; i < c->letters->classes; ++i) {
        uint32_t kinds = 0;
        for (uint32_t kind = 0; kind < TIT_PIXEL_KINDS; ++kind) {
            kinds |= (uint32_t)copied[TIT_PALETTE_CONTEXTS + i * TIT_PIXEL_KINDS + kind] << kind;
        }
        atomic_fetch_or(&c->copied[i], kinds);
    }
}

/* Turns the pixels of a group into symbols, and adds up what those cost. */
static void number_pixels(const coder *c, uint32_t index, uint32_t *numbers, uint32_t *spent) {
    const group_pixels *g = &c->pixels[index];
    uint16_t ways[TIT_MAX_CLASSES * TIT_PIXEL_KINDS];
    uint16_t row_ways[TIT_MOST_IN_ROW];
    for (uint32_t kind = 0; kind < c->letters->classes * TIT_PIXEL_KINDS; ++kind) {
        ways[kind] = tit_way_of(TIT_PALETTE_CONTEXTS + kind, c->predictors[kind]);
    }
    uint32_t sum = 0;
    for (uint32_t y = 0; y < g->height; ++y) {
        const size_t at = (size_t)y * g->width;
        const tit_pixel_row row = find_row(c, index, y);
        tit_symbol *symbols = c->groups[index].items + at;
        for (uint32_t x = 0; x < g->width; ++x) {
            row_ways[x] = ways[g->kinds[at + x]];
        }
        tit_number_row(&row, row_ways, c->letters->starts[class_of_row(c, index, y)], numbers + at, symbols);
        sum = tit_sum_costs(symbols, g->width, c->costs, TIT_PALETTE_CONTEXTS, sum, spent + at);
    }
    spent[(size_t)g->width * g->height] = sum;
}

static void write_group(void *context, uint32_t worker, uint32_t index) {
    coder *c = context;
    const uint32_t sum = tit_pool_sum_of(c->sums, c->count, worker, index);
    const group_pixels *g = &c->pixels[index];
    const uint32_t count = g->width * g->height;
    uint32_t *numbers = tit_new(((size_t)count * 2U + 1U) * sizeof *numbers);
    tit_copies copies = {0};
    c->groups[index].counts = &c->counts[sum];
    bool ok = numbers != NULL && tit_symbols_reserve(&c->groups[index], count + 2U);
    if (ok) {
        number_pixels(c, index, numbers, numbers + count);
        ok = tit_find_copies(&copies, numbers, numbers + count, count);
    }
    if (ok) {
        const tit_letters *l = c->letters;
        /* Distances go by the widest channel of a stream, and a single group shares one with the palette. */
        const bool with_palette = tit_frame_group_count(&l->frame) == 1U && l->colours > g->width;
        bool copied[TIT_MAX_CONTEXTS] = {false};
        tit_keep_symbols(&c->groups[index], count, &copies, tit_indexed_distances(l->classes),
                         with_palette ? l->colours : g->width, copied);
        note_copied(c, copied);
    } else {
        atomic_store(&c->failed, true);
    }
    tit_drop(copies.items);
    tit_drop(numbers);
}

static void free_coder(coder *c, uint32_t groups) {
    for (uint32_t i = 0; i < groups; ++i) {
        if (c->pixels != NULL) {
            tit_drop(c->pixels[i].kinds);
        }
        if (c->groups != NULL) {
            tit_drop(c->groups[i].items);
        }
    }
    tit_drop(c->pixels);
    tit_drop(c->guesses);
    tit_drop(c->groups);
    tit_drop(c->counts);
    tit_drop(c);
}

bool tit_add_letters(tit_file *file, tit_pool *pool, const tit_letters *letters) {
    const uint32_t groups = tit_frame_group_count(&letters->frame);
    coder *c = tit_new_zeroed(1, sizeof *c);
    if (c == NULL) {
        return false;
    }
    c->letters = letters;
    c->columns = (letters->frame.width + letters->frame.group_dim - 1U) / letters->frame.group_dim;
    c->count = groups;
    c->sums = tit_pool_sums(pool, groups);
    c->pixels = tit_new_zeroed(groups, sizeof *c->pixels);
    c->guesses = tit_new_zeroed(c->sums, sizeof *c->guesses);
    c->groups = tit_new_zeroed(groups, sizeof *c->groups);
    c->counts = tit_new_zeroed(c->sums, sizeof *c->counts);
    bool ok = c->pixels != NULL && c->guesses != NULL && c->groups != NULL && c->counts != NULL;
    if (ok) {
        tit_pool_run(pool, groups, read_group, c);
        ok = !atomic_load(&c->failed);
    }
    if (ok) {
        choose_guesses(c);
        tit_pool_run(pool, groups, write_group, c);
        for (uint32_t i = 1; i < c->sums; ++i) {
            tit_add_counts(c->counts, &c->counts[i], tit_indexed_contexts(letters->classes));
        }
        uint32_t copied[TIT_MAX_CLASSES];
        for (uint32_t i = 0; i < TIT_MAX_CLASSES; ++i) {
            copied[i] = atomic_load(&c->copied[i]);
        }
        const tit_indexed x = {
            .frame = letters->frame,
            .palette = letters->palette,
            .colours = letters->colours,
            .channels = letters->frame.has_alpha ? 4U : 3U,
            .classes = letters->classes,
            .starts = letters->starts,
            .predictors = c->predictors,
            .copied = copied,
            .stretches = letters->stretches,
            .groups = c->groups,
            .counts = c->counts,
        };
        tit_indexed_code code = {0};
        ok = !atomic_load(&c->failed) && tit_code_indexed(&code, pool, &x);
        file->is_refused = file->is_refused || !code.fits;
        ok = ok && (!code.fits || tit_add_indexed(file, &code, NULL));
    }
    free_coder(c, groups);
    return ok;
}
