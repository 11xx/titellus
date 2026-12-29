#include "pieces.h"

#include <stdatomic.h>
#include <string.h>

#include "cpu.h"
#include "logarithm.h"
#include "memory.h"

enum {
    CHUNK_PIXELS = 1 << 14, /* about, at least */
    CHUNKS = 64, /* that are enough for all threads; fewer have fewer colours in common */
    LARGE_PIXELS = 2048, /* of a piece whose changes are priced from every second row */
    PATCH_PIXELS = 4096, /* of a piece that is a part of something larger, as a wallpaper, more likely than letters */
    MANY_PIXELS = 1 << 15, /* in pieces that are photographs at first sight */
    COLOUR_BITS = 9,
    SHEET_BITS = 4000, /* of a sheet that would be there for photographs alone */
};

typedef struct patches {
    const tit_words *words;
    tit_matches *matches;
    uint32_t *list; /* of the large pieces */
    bool *is_photo; /* for each of the list */
    _Atomic bool failed;
} patches;

typedef struct reader {
    tit_pieces *pieces;
    _Atomic bool failed;
} reader;

/* Room for how often a span uses each colour of its chunk, all 0 between spans, and for a list of those it does. */
typedef struct chunk_notes {
    uint32_t *uses;
    uint32_t *found;
} chunk_notes;

/* What a pixel like all its neighbours takes less than its channels one by one. */
enum { EVEN_LESS = 3 * TIT_PRICE_LEAST - 2 };

/* What a row takes as changes. Nothing is above the first one, and nothing to the left of any. */
static uint32_t price_row_plainly(const uint32_t *row, const uint32_t *above, uint32_t width) {
    uint32_t sum = 0;
    uint32_t left = 0;
    uint32_t up_left = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t up = (above != NULL) ? above[x] : 0U;
        const uint32_t is_even = (uint32_t)(((row[x] ^ left) | (row[x] ^ up) | (row[x] ^ up_left)) == 0U);
        sum += tit_price_change(row[x], left, up, up_left) - is_even * (uint32_t)EVEN_LESS;
        left = row[x];
        up_left = up;
    }
    return sum;
}

#if TIT_X86

#include <immintrin.h>

/* Cells as numbers of 16 bits: red and blue side by side, and green twice. */
typedef struct wide_cells {
    __m256i red_blue;
    __m256i green;
} wide_cells;

TIT_AVX2 static inline wide_cells widen(__m256i cells) {
    const __m256i tops = _mm256_mullo_epi16(cells, _mm256_set1_epi32(32 << 16 | 128)); /* 9 bits each, on top */
    const __m256i green = _mm256_srai_epi32(_mm256_slli_epi32(cells, 14), 23);
    return (wide_cells){
        .red_blue = _mm256_srai_epi16(tops, 7),
        .green = _mm256_blend_epi16(green, _mm256_slli_epi32(green, 16), 0xAA),
    };
}

/* As tit_channel_change. */
TIT_AVX2 static inline __m256i find_change(__m256i cell, __m256i left, __m256i up, __m256i up_left) {
    const __m256i sum = _mm256_sub_epi16(_mm256_add_epi16(left, up), up_left);
    const __m256i low = _mm256_min_epi16(left, up);
    const __m256i high = _mm256_max_epi16(left, up);
    return _mm256_sub_epi16(cell, _mm256_min_epi16(_mm256_max_epi16(sum, low), high));
}

/* As tit_price_size, but for TIT_PRICE_LESS. */
TIT_AVX2 static inline __m256i price_sizes(__m256i sizes) {
    const __m256i bits = _mm256_castps_si256(_mm256_cvtepi32_ps(sizes));
    return _mm256_max_epi32(_mm256_srli_epi32(bits, TIT_PRICE_SHIFT),
                            _mm256_set1_epi32(TIT_PRICE_LESS + TIT_PRICE_LEAST));
}

/* The same as price_row_plainly. Up to seven cells behind the row are loaded too. */
TIT_AVX2 static uint32_t price_row_avx2(const uint32_t *row, const uint32_t *above, uint32_t width) {
    const __m256i places = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i none = _mm256_setzero_si256();
    __m256i sums = none;
    __m256i evens = none;
    __m256i former = none; /* the cells of the block before */
    __m256i former_up = none;
    for (uint32_t x = 0; x < width; x += 8U) {
        const __m256i used = _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)(width - x)), places);
        const __m256i cell = _mm256_loadu_si256((const __m256i *)(const void *)(row + x));
        const __m256i up = (above != NULL) ? _mm256_loadu_si256((const __m256i *)(const void *)(above + x)) : none;
        const __m256i left = _mm256_alignr_epi8(cell, _mm256_permute2x128_si256(former, cell, 0x21), 12);
        const __m256i up_left = _mm256_alignr_epi8(up, _mm256_permute2x128_si256(former_up, up, 0x21), 12);
        former = cell;
        former_up = up;
        const __m256i unlike = _mm256_or_si256(
            _mm256_or_si256(_mm256_xor_si256(cell, left), _mm256_xor_si256(cell, up)), _mm256_xor_si256(cell, up_left));
        const wide_cells c = widen(cell);
        const wide_cells l = widen(left);
        const wide_cells u = widen(up);
        const wide_cells ul = widen(up_left);
        const __m256i green = find_change(c.green, l.green, u.green, ul.green);
        const __m256i red_blue = _mm256_sub_epi16(find_change(c.red_blue, l.red_blue, u.red_blue, ul.red_blue), green);
        const __m256i low = _mm256_set1_epi32(0xFFFF);
        const __m256i sizes = _mm256_abs_epi16(red_blue);
        const __m256i price =
            _mm256_add_epi32(_mm256_add_epi32(price_sizes(_mm256_and_si256(_mm256_abs_epi16(green), low)),
                                              price_sizes(_mm256_and_si256(sizes, low))),
                             price_sizes(_mm256_srli_epi32(sizes, 16)));
        sums = _mm256_add_epi32(sums, _mm256_and_si256(price, used));
        evens = _mm256_sub_epi32(evens, _mm256_and_si256(_mm256_cmpeq_epi32(unlike, none), used));
    }
    uint32_t sum[8];
    uint32_t even[8];
    _mm256_storeu_si256((__m256i *)(void *)sum, sums);
    _mm256_storeu_si256((__m256i *)(void *)even, evens);
    uint32_t total = 0;
    for (uint32_t i = 0; i < 8U; ++i) {
        total += sum[i] - even[i] * (uint32_t)EVEN_LESS;
    }
    return total - width * 3U * (uint32_t)TIT_PRICE_LESS;
}

#endif

static uint32_t price_row(const uint32_t *row, const uint32_t *above, uint32_t width) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return price_row_avx2(row, above, width);
    }
#endif
    return price_row_plainly(row, above, width);
}

/* What the colours of a span take as places in a palette, with about half of what each takes in the palette itself. */
static void price_places(tit_span *span, const tit_tally *tallies) {
    uint32_t ink = 1;
    for (uint32_t i = 0; i < span->tally_count; ++i) {
        ink += tallies[i].uses;
    }
    const float log_ink = tit_log2(ink);
    float bits = 0.0F;
    for (uint32_t i = 0; i < span->tally_count; ++i) {
        const uint32_t uses = tallies[i].uses;
        bits += (float)uses * (1.5F + 0.5F * (log_ink - tit_log2(uses))) + (float)COLOUR_BITS;
    }
    span->places = (uint64_t)(16.0F * bits);
}

/* A bit for each of up to 64 cells that is not 0. */
static uint64_t find_ink_plainly(const uint32_t *cells, uint32_t count) {
    uint64_t ink = 0;
    for (uint32_t i = 0; i < count; ++i) {
        ink |= (uint64_t)(cells[i] != 0U) << i;
    }
    return ink;
}

#if TIT_X86
TIT_AVX2 static uint64_t find_ink_avx2(const uint32_t *cells, uint32_t count) {
    uint64_t ink = 0;
    uint32_t i = 0;
    for (; i + 8U <= count; i += 8U) {
        const __m256i eight = _mm256_loadu_si256((const __m256i *)(const void *)(cells + i));
        const __m256i blank = _mm256_cmpeq_epi32(eight, _mm256_setzero_si256());
        ink |= (uint64_t)(~(uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(blank)) & 0xFFU) << i;
    }
    for (; i < count; ++i) {
        ink |= (uint64_t)(cells[i] != 0U) << i;
    }
    return ink;
}
#endif

static uint64_t find_ink(const uint32_t *cells, uint32_t count) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return find_ink_avx2(cells, count);
    }
#endif
    return find_ink_plainly(cells, count);
}

/* Numbers the colours of a row of a span and counts them. found is how many the span has had so far. */
static bool number_row(tit_colours *colours, const uint32_t *row, uint32_t width, uint32_t *to,
                       const chunk_notes *notes, uint32_t *found) {
    uint32_t count = *found;
    memset(to, 0, width * sizeof *to);
    for (uint32_t x = 0; x < width; x += 64U) {
        uint64_t ink = find_ink(row + x, (width - x < 64U) ? width - x : 64U);
        for (; ink != 0U; ink &= ink - 1U) {
            const uint32_t at = x + (uint32_t)__builtin_ctzll(ink);
            const uint32_t number = tit_colours_find(colours, row[at]);
            if (number == UINT32_MAX) {
                return false;
            }
            to[at] = number;
            notes->found[count] = number;
            count += (notes->uses[number] == 0U) ? 1U : 0U; /* no branch, because nobody could foresee it */
            notes->uses[number] += 1U;
        }
    }
    *found = count;
    return true;
}

static bool read_span(reader *r, tit_chunk *chunk, uint32_t index, const chunk_notes *notes) {
    tit_pieces *p = r->pieces;
    tit_span *span = &p->spans[index];
    const tit_piece *piece = &p->matches->pieces[span->piece];
    const uint32_t stride = p->words->words[piece->word].width;
    uint32_t *to = p->pixels + span->pixels;
    const uint32_t step = ((size_t)piece->width * piece->height > LARGE_PIXELS) ? 2U : 1U; /* some rows say enough */
    for (uint32_t y = span->y; y < span->y + span->rows; ++y, to += piece->width) {
        const uint32_t *row = tit_piece_cells(p->words, piece, y);
        if (step == 1U || (y - span->y) % 2U == 0U) {
            const uint32_t rows = (y + step <= span->y + span->rows) ? step : 1U;
            span->changes += rows * price_row(row, (y > 0U) ? row - stride : NULL, piece->width);
        }
        if (!number_row(&chunk->colours, row, piece->width, to, notes, &span->tally_count)) {
            return false;
        }
    }
    tit_tally *tallies = p->tallies + span->tallies;
    for (uint32_t i = 0; i < span->tally_count; ++i) {
        const uint32_t number = notes->found[i];
        tallies[i] = (tit_tally){.number = number, .uses = notes->uses[number]};
        notes->uses[number] = 0;
    }
    price_places(span, tallies);
    return true;
}

static void read_chunk(void *context, uint32_t worker, uint32_t index) {
    reader *r = context;
    (void)worker;
    tit_chunk *chunk = &r->pieces->chunks[index];
    const size_t most = chunk->pixel_count + 1U; /* colours, with the ground */
    uint32_t *memory = tit_new_zeroed(most * 2U + 1U, sizeof *memory);
    bool ok =
        memory != NULL && tit_colours_open(&chunk->colours) && tit_colours_add(&chunk->colours, 0U, 0U) != UINT32_MAX;
    const chunk_notes notes = {.uses = memory, .found = ok ? memory + most : NULL};
    for (uint32_t i = chunk->first; ok && i < chunk->end; ++i) {
        ok = read_span(r, chunk, i, &notes);
    }
    tit_drop(memory);
    if (!ok) {
        atomic_store(&r->failed, true);
    }
}

/* Cuts the pieces into spans and the spans into chunks; without memory for them it only counts. */
static size_t cut_pieces(tit_pieces *p, size_t chunk_pixels) {
    size_t pixels = 0;
    size_t in_chunk = chunk_pixels;
    p->span_count = 0;
    p->chunk_count = 0;
    for (uint32_t i = 0; i < p->matches->piece_count; ++i) {
        const tit_piece *piece = &p->matches->pieces[i];
        for (uint32_t y = 0; piece->sheet == TIT_LETTERS && y < piece->height;) {
            if (in_chunk >= chunk_pixels) {
                if (p->chunks != NULL) {
                    p->chunks[p->chunk_count] = (tit_chunk){.first = p->span_count, .pixels = pixels};
                }
                p->chunk_count += 1U;
                in_chunk = 0;
            }
            const uint32_t room = (uint32_t)((chunk_pixels - in_chunk + piece->width - 1U) / piece->width);
            const uint32_t rows = (piece->height - y < room) ? piece->height - y : room;
            const size_t size = (size_t)rows * piece->width;
            in_chunk += size;
            if (p->chunks != NULL) {
                p->spans[p->span_count] =
                    (tit_span){.piece = i, .y = y, .rows = rows, .pixels = pixels, .tallies = pixels};
                p->chunks[p->chunk_count - 1U].end = p->span_count + 1U;
                p->chunks[p->chunk_count - 1U].pixel_count = in_chunk;
            }
            p->span_count += 1U;
            pixels += size;
            y += rows;
        }
    }
    return pixels;
}

/* Whether a piece is a photograph whatever colours the others have. A large one has to prove that it is none. */
static bool is_photograph(const tit_piece *piece, uint64_t changes, uint64_t places) {
    const bool is_large = (size_t)piece->width * piece->height > PATCH_PIXELS;
    return is_large ? changes * 7U < places * 10U : changes * 3U < places * 2U;
}

/* Takes the pieces that are photographs off the letters. */
static void set_photographs_apart(const tit_pieces *p, tit_matches *matches) {
    uint64_t saved = 0;
    bool has_photographs = false;
    for (uint32_t round = 0; round < 2U; ++round) { /* the first one only finds out whether there are enough */
        for (uint32_t i = 0; i < p->span_count;) {
            const uint32_t piece = p->spans[i].piece;
            uint64_t changes = 0;
            uint64_t places = 0;
            for (; i < p->span_count && p->spans[i].piece == piece; ++i) {
                changes += p->spans[i].changes;
                places += p->spans[i].places;
            }
            if (is_photograph(&matches->pieces[piece], changes, places)) {
                saved += (places > changes) ? places - changes : 0U;
                if (round == 1U) {
                    matches->pieces[piece].sheet = TIT_PHOTOS;
                }
            }
        }
        for (uint32_t i = 0; round == 0U && i < matches->piece_count; ++i) {
            has_photographs = has_photographs || matches->pieces[i].sheet == TIT_PHOTOS;
        }
        if (!has_photographs && saved < SHEET_BITS * 16U) {
            return;
        }
    }
}

/* Counts how often the letters of a chunk use its colours. */
static void count_uses(void *context, uint32_t worker, uint32_t index) {
    const tit_pieces *p = context;
    (void)worker;
    tit_chunk *chunk = &p->chunks[index];
    for (uint32_t s = chunk->first; s < chunk->end; ++s) {
        const tit_tally *tallies = p->tallies + p->spans[s].tallies;
        const bool is_letter = p->matches->pieces[p->spans[s].piece].sheet == TIT_LETTERS;
        for (uint32_t t = 0; is_letter && t < p->spans[s].tally_count; ++t) {
            chunk->colours.uses[tallies[t].number] += tallies[t].uses;
        }
    }
}

static void renumber_tallies(void *context, uint32_t worker, uint32_t index) {
    const tit_pieces *p = context;
    (void)worker;
    const tit_chunk *chunk = &p->chunks[index];
    for (uint32_t s = chunk->first; s < chunk->end; ++s) {
        tit_tally *tallies = p->tallies + p->spans[s].tallies;
        for (uint32_t t = 0; t < p->spans[s].tally_count; ++t) {
            tallies[t].number = chunk->numbers[tallies[t].number];
        }
    }
}

/* Gives the colours that the letters of all chunks have one numbering. */
static bool join_chunks(tit_pieces *p, tit_pool *pool) {
    bool ok = tit_colours_open(&p->colours) && tit_colours_add(&p->colours, 0U, 1U) != UINT32_MAX;
    tit_pool_run(pool, p->chunk_count, count_uses, p);
    for (uint32_t i = 0; ok && i < p->chunk_count; ++i) {
        tit_chunk *chunk = &p->chunks[i];
        chunk->numbers = tit_new_zeroed(chunk->colours.count, sizeof *chunk->numbers);
        ok = chunk->numbers != NULL;
        for (uint32_t k = 1; ok && k < chunk->colours.count; ++k) {
            if (chunk->colours.uses[k] == 0U) {
                continue;
            }
            chunk->numbers[k] = tit_colours_add(&p->colours, chunk->colours.values[k], chunk->colours.uses[k]);
            ok = chunk->numbers[k] != UINT32_MAX;
        }
    }
    if (ok) {
        tit_pool_run(pool, p->chunk_count, renumber_tallies, p);
    }
    return ok;
}

/* A quarter of a large piece is enough to see that it is a photograph where it is one clearly. */
static bool look_at_patch(const tit_words *words, const tit_piece *piece, bool *is_photo) {
    tit_colours colours = {0};
    const uint32_t stride = words->words[piece->word].width;
    const uint32_t rows = piece->height / 4U;
    const uint32_t first = piece->height / 2U - rows / 2U;
    uint64_t changes = 0;
    uint32_t ink = 1;
    bool ok = tit_colours_open(&colours);
    for (uint32_t y = first; ok && y < first + rows; ++y) {
        const uint32_t *row = tit_piece_cells(words, piece, y);
        changes += price_row(row, row - stride, piece->width);
        for (uint32_t x = 0; ok && x < piece->width; ++x) {
            ink += (row[x] != 0U) ? 1U : 0U;
            ok = row[x] == 0U || tit_colours_add(&colours, row[x], 1U) != UINT32_MAX;
        }
    }
    const float log_ink = tit_log2(ink);
    float places = 0.0F;
    for (uint32_t i = 0; ok && i < colours.count; ++i) {
        places += (float)colours.uses[i] * (1.5F + 0.5F * (log_ink - tit_log2(colours.uses[i])));
    }
    /* In all of the piece each colour comes more often, so that what it takes itself weighs less. */
    places += (float)COLOUR_BITS * 0.5F * (float)colours.count;
    *is_photo = (float)changes < 16.0F * places;
    tit_colours_close(&colours);
    return ok;
}

static void look_at_piece(void *context, uint32_t worker, uint32_t index) {
    patches *p = context;
    (void)worker;
    if (!look_at_patch(p->words, &p->matches->pieces[p->list[index]], &p->is_photo[index])) {
        atomic_store(&p->failed, true);
    }
}

/* Makes large pieces photographs before their colours are read, where there are enough of them to save time. */
static bool look_at_patches(tit_pool *pool, const tit_words *words, tit_matches *matches) {
    patches p = {
        .words = words,
        .matches = matches,
        .list = tit_new((matches->piece_count + 1U) * sizeof *p.list),
        .is_photo = tit_new((matches->piece_count + 1U) * sizeof *p.is_photo),
    };
    const bool ok = p.list != NULL && p.is_photo != NULL;
    uint32_t count = 0;
    for (uint32_t i = 0; ok && i < matches->piece_count; ++i) {
        const tit_piece *piece = &matches->pieces[i];
        if (piece->sheet == TIT_LETTERS && (size_t)piece->width * piece->height > PATCH_PIXELS) {
            p.list[count++] = i;
        }
    }
    tit_pool_run(pool, count, look_at_piece, &p);
    const bool failed = !ok || atomic_load(&p.failed);
    size_t pixels = 0;
    for (uint32_t i = 0; !failed && i < count; ++i) {
        const tit_piece *piece = &matches->pieces[p.list[i]];
        pixels += p.is_photo[i] ? (size_t)piece->width * piece->height : 0U;
    }
    for (uint32_t i = 0; pixels > MANY_PIXELS && i < count; ++i) {
        matches->pieces[p.list[i]].sheet = p.is_photo[i] ? TIT_PHOTOS : TIT_LETTERS;
    }
    tit_drop(p.list);
    tit_drop(p.is_photo);
    return !failed;
}

bool tit_read_pieces(tit_pieces *p, tit_pool *pool, const tit_words *words, tit_matches *matches) {
    *p = (tit_pieces){.words = words, .matches = matches};
    if (!look_at_patches(pool, words, matches)) {
        return false;
    }
    const size_t pixels = cut_pieces(p, CHUNK_PIXELS);
    const size_t chunk_pixels = (pixels / CHUNKS > CHUNK_PIXELS) ? pixels / CHUNKS : CHUNK_PIXELS;
    (void)cut_pieces(p, chunk_pixels);
    p->spans = tit_new((p->span_count + 1U) * sizeof *p->spans);
    p->pixels = tit_new((pixels + 1U) * sizeof *p->pixels);
    p->tallies = tit_new((pixels + 1U) * sizeof *p->tallies);
    p->chunks = tit_new_zeroed(p->chunk_count + 1U, sizeof *p->chunks);
    if (p->spans == NULL || p->pixels == NULL || p->tallies == NULL || p->chunks == NULL) {
        return false;
    }
    (void)cut_pieces(p, chunk_pixels);
    reader r = {.pieces = p};
    tit_pool_run(pool, p->chunk_count, read_chunk, &r);
    if (atomic_load(&r.failed)) {
        return false;
    }
    set_photographs_apart(p, matches);
    return join_chunks(p, pool);
}

void tit_free_pieces(tit_pieces *p) {
    for (uint32_t i = 0; p->chunks != NULL && i < p->chunk_count; ++i) {
        tit_colours_close(&p->chunks[i].colours);
        tit_drop(p->chunks[i].numbers);
    }
    tit_colours_close(&p->colours);
    tit_drop(p->chunks);
    tit_drop(p->spans);
    tit_drop(p->pixels);
    tit_drop(p->tallies);
    *p = (tit_pieces){0};
}
