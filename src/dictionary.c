#include "dictionary.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"
#include "slots.h"

enum {
    MAX_GAP = 12, /* from one column with ink to the next in a piece, at most */
};

typedef struct planner {
    tit_step_back *closed; /* up to a column, with no new piece going on */
    tit_step_back *open; /* with one */
    size_t closed_capacity;
    size_t open_capacity;
} planner;

const tit_column *tit_glyph_columns(const tit_words *words, const tit_glyph *g) {
    return words->columns + words->words[g->word].columns + g->x;
}

#if TIT_VECTORS

#include "vectors.h"

/* Up to seven cells behind each row are loaded too. */
TIT_AVX2 static bool same_box_avx2(const uint32_t *a, uint32_t stride_a, const uint32_t *b, uint32_t stride_b,
                                   uint32_t width, uint32_t height) {
    const uint32_t whole = (width - 1U) / 8U * 8U;
    const __m256i used =
        _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)(width - whole)), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
    for (uint32_t y = 0; y < height; ++y, a += stride_a, b += stride_b) {
        __m256i unlike = _mm256_setzero_si256();
        for (uint32_t x = 0; x < whole; x += 8U) {
            unlike =
                _mm256_or_si256(unlike, _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(const void *)(a + x)),
                                                         _mm256_loadu_si256((const __m256i *)(const void *)(b + x))));
        }
        const __m256i last = _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(const void *)(a + whole)),
                                              _mm256_loadu_si256((const __m256i *)(const void *)(b + whole)));
        unlike = _mm256_or_si256(unlike, _mm256_and_si256(last, used));
        if (_mm256_testz_si256(unlike, unlike) == 0) {
            return false;
        }
    }
    return true;
}

#endif

/* Whether two boxes of cells of words are alike. */
bool tit_same_box(const uint32_t *a, uint32_t stride_a, const uint32_t *b, uint32_t stride_b, uint32_t width,
                  uint32_t height) {
#if TIT_VECTORS
    if (width > 0U && tit_cpu_has_vectors()) {
        return same_box_avx2(a, stride_a, b, stride_b, width, height);
    }
#endif
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t *row_a = a + (size_t)y * stride_a;
        const uint32_t *row_b = b + (size_t)y * stride_b;
        uint32_t unlike = 0;
        for (uint32_t x = 0; x < width; ++x) {
            unlike |= row_a[x] ^ row_b[x];
        }
        if (unlike != 0U) {
            return false;
        }
    }
    return true;
}

void tit_find_column_rows(const tit_column *columns, uint32_t count, uint32_t *top, uint32_t *end) {
    *top = UINT32_MAX;
    *end = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (columns[i].end != 0U) {
            *top = (columns[i].top < *top) ? columns[i].top : *top;
            *end = (columns[i].end > *end) ? columns[i].end : *end;
        }
    }
}

/* Gives each glyph the first one with its hash, which is an entry. */
static bool find_entries(tit_dictionary *d) {
    const tit_words *words = d->words;
    const uint32_t shift = tit_slot_shift(words->glyph_count * 2U);
    const uint32_t mask = (uint32_t)((UINT64_C(1) << (64U - shift)) - 1U);
    uint32_t *table = tit_new_zeroed((size_t)mask + 1U, sizeof *table);
    d->entry_of = tit_new((words->glyph_count + 1U) * sizeof *d->entry_of);
    d->entries = tit_new((words->glyph_count + 1U) * sizeof *d->entries);
    const bool ok = table != NULL && d->entry_of != NULL && d->entries != NULL;
    uint32_t columns = 0;
    for (uint32_t i = 0; ok && i < words->glyph_count; ++i) {
        const tit_glyph *g = &words->glyphs[i];
        uint32_t at = tit_slot(g->hash, shift);
        uint32_t tries = mask; /* in a full table, as only one with the most slots can be, the last one is taken over */
        while (table[at] != 0U && words->glyphs[d->entries[table[at] - 1U].glyph].hash != g->hash && tries > 0U) {
            at = (at + 1U) & mask;
            tries -= 1U;
        }
        if (table[at] == 0U || tries == 0U) {
            d->entries[d->entry_count++] = (tit_entry){.glyph = i, .start = columns};
            table[at] = d->entry_count;
            columns += g->width;
        }
        d->entry_of[i] = table[at] - 1U;
    }
    tit_drop(table);
    if (ok) {
        d->entries[d->entry_count].start = columns;
    }
    return ok;
}

bool tit_is_new_glyph(const tit_dictionary *d, uint32_t glyph) {
    return d->entries[d->entry_of[glyph]].glyph == glyph;
}

/* Hashes can agree by chance, so the cells themselves decide. */
static void check_batch(void *context, uint32_t worker, uint32_t index) {
    tit_dictionary *d = context;
    (void)worker;
    const tit_words *words = d->words;
    for (uint32_t i = d->batches[index].first; i < d->batches[index].end; ++i) {
        if (tit_is_new_glyph(d, i)) {
            continue;
        }
        const tit_glyph *g = &words->glyphs[i];
        const tit_glyph *e = &words->glyphs[d->entries[d->entry_of[i]].glyph];
        const tit_word *a = &words->words[g->word];
        const tit_word *b = &words->words[e->word];
        if (g->width != e->width || g->height != e->height ||
            !tit_same_box(words->cells + a->cells + (size_t)g->top * a->width + g->x, a->width,
                          words->cells + b->cells + (size_t)e->top * b->width + e->x, b->width, g->width, g->height)) {
            d->entry_of[i] = TIT_NONE;
            atomic_store(&d->has_lies, true);
        }
    }
}

/* Gives glyphs whose hash has lied entries of their own, and keeps the entries in the order of their glyphs. */
static bool settle_lies(tit_dictionary *d) {
    const uint32_t glyphs = (uint32_t)d->words->glyph_count;
    tit_entry *entries = tit_new((glyphs + 1U) * sizeof *entries);
    uint32_t *moved = tit_new((d->entry_count + 1U) * sizeof *moved);
    const bool ok = entries != NULL && moved != NULL;
    uint32_t count = 0;
    uint32_t columns = 0;
    for (uint32_t i = 0; ok && i < glyphs; ++i) {
        const uint32_t old = d->entry_of[i];
        if (old != TIT_NONE && d->entries[old].glyph != i) {
            d->entry_of[i] = moved[old];
            continue;
        }
        if (old != TIT_NONE) {
            moved[old] = count;
        }
        entries[count] = (tit_entry){.glyph = i, .start = columns};
        d->entry_of[i] = count++;
        columns += d->words->glyphs[i].width;
    }
    tit_drop(moved);
    if (!ok) {
        tit_drop(entries);
        return false;
    }
    entries[count].start = columns;
    tit_drop(d->entries);
    d->entries = entries;
    d->entry_count = count;
    return true;
}

static uint64_t mix_key(uint64_t key, uint64_t more) {
    key = (key ^ more) * UINT64_C(0x9E3779B97F4A7C15);
    return key ^ key >> 29U;
}

/* What tells a column apart that stands beside another one. */
static uint64_t beside(const tit_column *first, const tit_column *column) {
    const uint32_t top = (uint32_t)column->top - first->top + 0x10000U;
    return column->hash + top * UINT64_C(0xD6E8FEB86659FD93);
}

static uint64_t near_key(const tit_column *columns) {
    uint64_t key = columns[0].hash;
    for (uint32_t i = 1; i < TIT_QUAD; ++i) {
        key = mix_key(key, beside(&columns[0], &columns[i]));
    }
    return key;
}

/* The key of TIT_LONG columns from those of their halves. */
static uint64_t far_key(const tit_column *columns, uint64_t first, uint64_t second) {
    const uint32_t top = (uint32_t)columns[TIT_QUAD].top - columns[0].top + 0x10000U;
    return mix_key(first, second + top * UINT64_C(0xD6E8FEB86659FD93));
}

tit_reach_keys tit_find_keys(const tit_column *columns, uint32_t count) {
    tit_reach_keys keys = {.has = {[TIT_NEAR] = count >= TIT_QUAD, [TIT_FAR] = count >= TIT_LONG}};
    keys.of[TIT_NEAR] = keys.has[TIT_NEAR] ? near_key(columns) : 0U;
    if (keys.has[TIT_FAR]) {
        keys.of[TIT_FAR] = far_key(columns, keys.of[TIT_NEAR], near_key(columns + TIT_QUAD));
    }
    return keys;
}

bool tit_open_chains(tit_chains *c, size_t columns) {
    *c = (tit_chains){.shift = tit_slot_shift(columns), .hashes = tit_new((columns + 1U) * sizeof *c->hashes)};
    bool ok = c->hashes != NULL;
    for (uint32_t r = 0; r < TIT_REACHES; ++r) {
        c->before[r] = tit_new_zeroed(columns + 1U, sizeof *c->before[r]);
        c->heads[r] = tit_new_zeroed((size_t)1 << (64U - c->shift), sizeof *c->heads[r]);
        ok = ok && c->before[r] != NULL && c->heads[r] != NULL;
    }
    return ok;
}

void tit_free_chains(tit_chains *c) {
    tit_drop(c->hashes);
    for (uint32_t r = 0; r < TIT_REACHES; ++r) {
        tit_drop(c->before[r]);
        tit_drop(c->heads[r]);
    }
}

static void link(tit_chains *c, tit_reach reach, uint64_t key, uint32_t at) {
    uint32_t *head = &c->heads[reach][tit_slot(key, c->shift)];
    c->before[reach][at] = *head;
    *head = at + 1U;
}

void tit_add_columns(tit_chains *c, const tit_column *columns, uint32_t count) {
    uint64_t keys[TIT_QUAD] = {0}; /* of the last columns with one, each in the place that its number has here */
    uint32_t inked = 0; /* columns without a blank one, up to this one */
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = c->count + i;
        c->hashes[at] = columns[i].hash;
        inked = (columns[i].end != 0U) ? inked + 1U : 0U;
        if (inked < TIT_QUAD) {
            continue;
        }
        const uint64_t key = near_key(columns + i + 1U - TIT_QUAD);
        link(c, TIT_NEAR, key, at + 1U - TIT_QUAD);
        if (inked >= TIT_LONG) {
            const uint64_t far = far_key(columns + i + 1U - TIT_LONG, keys[i % TIT_QUAD], key);
            link(c, TIT_FAR, far, at + 1U - TIT_LONG);
        }
        keys[i % TIT_QUAD] = key;
    }
    c->count += count;
}

/* Links the places in the dictionary where probably the same few columns begin. */
static bool link_columns(tit_dictionary *d) {
    const size_t count = d->entries[d->entry_count].start;
    d->owners = tit_new((count + 1U) * sizeof *d->owners);
    if (d->owners == NULL || !tit_open_chains(&d->chains, count)) {
        return false;
    }
    for (uint32_t i = 0; i < d->entry_count; ++i) {
        const tit_glyph *g = &d->words->glyphs[d->entries[i].glyph];
        for (uint32_t x = 0; x < g->width; ++x) {
            d->owners[d->entries[i].start + x] = i;
        }
        tit_add_columns(&d->chains, tit_glyph_columns(d->words, g), g->width);
    }
    return true;
}

static tit_columns_view view_entry(const tit_dictionary *d, uint32_t column) {
    const tit_entry *e = &d->entries[d->owners[column]];
    const tit_glyph *g = &d->words->glyphs[e->glyph];
    const tit_word *w = &d->words->words[g->word];
    const uint32_t x = g->x + column - e->start;
    return (tit_columns_view){
        .columns = d->words->columns + w->columns + x,
        .cells = d->words->cells + w->cells + x,
        .stride = w->width,
        .count = e[1].start - column,
    };
}

uint32_t tit_match_length(const tit_column *a, const tit_column *b, uint32_t limit) {
    uint32_t i = 0;
    while (i < limit && a[i].hash == b[i].hash && a[i].top - a[0].top == b[i].top - b[0].top) {
        i += 1U;
    }
    return i;
}

bool tit_same_part(const tit_words *words, const tit_word *w, uint32_t x, const tit_columns_view *from,
                   uint32_t length) {
    uint32_t top_a = 0;
    uint32_t end_a = 0;
    uint32_t top_b = 0;
    uint32_t end_b = 0;
    tit_find_column_rows(words->columns + w->columns + x, length, &top_a, &end_a);
    tit_find_column_rows(from->columns, length, &top_b, &end_b);
    return end_a - top_a == end_b - top_b &&
           tit_same_box(words->cells + w->cells + (size_t)top_a * w->width + x, w->width,
                        from->cells + (size_t)top_b * from->stride, from->stride, length, end_a - top_a);
}

void tit_offer(tit_step_back *step, uint32_t cost, uint32_t from, uint32_t source) {
    if (cost < step->cost) {
        *step = (tit_step_back){.cost = cost, .from = from, .source = source};
    }
}

/* Offers the longest stretch found that goes on from here inside a new glyph, whose own column there is given. */
static uint32_t try_part(const tit_dictionary *d, planner *p, const tit_word *w, uint32_t x, uint32_t end,
                         uint32_t column) {
    const tit_column *own = d->words->columns + w->columns + x;
    uint32_t longest = 0;
    uint32_t source = TIT_NONE;
    const uint64_t *hashes = d->chains.hashes;
    for (uint32_t r = 0; r < TIT_REACHES && longest < TIT_LONG; ++r) {
        const uint32_t *before = d->chains.before[r];
        uint32_t candidate = before[column];
        for (uint32_t tries = (r == TIT_FAR) ? TIT_LONG_TRIES : TIT_TRIES;
             candidate != 0U && x + longest < end && tries > 0U; --tries) {
            const uint32_t at = candidate - 1U;
            candidate = before[at];
            /* One column more has to agree, which begins no later than one of the own glyph, so there is one. */
            if (hashes[at + longest] != own[longest].hash) {
                continue;
            }
            const tit_columns_view from = view_entry(d, at);
            uint32_t limit = (from.count < end - x) ? from.count : end - x;
            limit = (limit < column - at) ? limit : column - at;
            const uint32_t length = tit_match_length(own, from.columns, limit);
            if (length > longest) {
                longest = length;
                source = at;
            }
        }
    }
    if (longest < TIT_QUAD) {
        return 0U;
    }
    const tit_columns_view from = view_entry(d, source);
    if (!tit_same_part(d->words, w, x, &from, longest)) {
        return 0U;
    }
    tit_offer(&p->closed[x + longest], p->closed[x].cost + TIT_PART_BITS, x, source);
    return longest;
}

/* Finds the cheapest of the ways that are tried to write a word that has new glyphs. */
static void plan_word(const tit_dictionary *d, planner *p, const tit_word *w, uint32_t glyph, uint32_t glyphs_end) {
    const tit_column *columns = d->words->columns + w->columns;
    for (uint32_t x = 0; x <= w->width; ++x) {
        p->closed[x].cost = UINT32_MAX;
        p->open[x].cost = UINT32_MAX;
    }
    p->closed[0] = (tit_step_back){.source = TIT_NONE};
    uint32_t new_end = 0; /* where the new glyph ends */
    uint32_t own = 0; /* where its columns lie in the dictionary, less those of the word before it */
    uint32_t covered = 0; /* the end of a long match */
    for (uint32_t x = 0; x < w->width; ++x) {
        if (p->open[x].cost < p->closed[x].cost) {
            p->closed[x] = (tit_step_back){.cost = p->open[x].cost, .from = x, .source = TIT_NONE};
        }
        const uint32_t closed = p->closed[x].cost;
        const uint32_t open = p->open[x].cost;
        if (columns[x].end == 0U) {
            tit_offer(&p->closed[x + 1U], closed, x, x);
            if (open != UINT32_MAX) {
                tit_offer(&p->open[x + 1U], open + 1U, x, TIT_NONE);
            }
            continue;
        }
        if (glyph < glyphs_end && d->words->glyphs[glyph].x == x) {
            const uint32_t e = d->entry_of[glyph];
            const uint32_t width = d->words->glyphs[glyph].width;
            if (!tit_is_new_glyph(d, glyph)) {
                tit_offer(&p->closed[x + width], closed + TIT_USED_CUT_BITS, x, d->entries[e].start);
            } else {
                new_end = x + width;
                own = d->entries[e].start - x;
            }
            glyph += 1U;
        }
        if (x + TIT_QUAD <= new_end && x >= covered) {
            const uint32_t length = try_part(d, p, w, x, new_end, own + x);
            covered = (length > 4U * TIT_QUAD) ? x + length - 2U * TIT_QUAD : 0U;
        }
        const uint32_t cost = TIT_COLUMN_BITS + columns[x].ink * TIT_INK_BITS;
        tit_offer(&p->open[x + 1U], closed + TIT_NEW_CUT_BITS + cost, x, x);
        if (open != UINT32_MAX) {
            tit_offer(&p->open[x + 1U], open + cost, x, TIT_NONE);
        }
    }
    if (p->open[w->width].cost < p->closed[w->width].cost) {
        p->closed[w->width] = (tit_step_back){.cost = p->open[w->width].cost, .from = w->width, .source = TIT_NONE};
    }
}

static bool add_segment(tit_batch *b, tit_segment s) {
    tit_segment *grown = tit_grow(b->segments, &b->capacity, b->count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    b->segments = grown;
    grown[b->count++] = s;
    return true;
}

/* Cuts new columns where they are blank for long or the sheet would be too narrow. */
static bool add_new(tit_batch *b, uint32_t word, const tit_column *columns, uint32_t x, uint32_t end) {
    while (x < end) {
        if (columns[x].end == 0U) {
            x += 1U;
            continue;
        }
        const uint32_t limit = (end - x < TIT_MAX_PIECE_WIDTH) ? end : x + TIT_MAX_PIECE_WIDTH;
        uint32_t last = x; /* the last one that is not blank */
        uint32_t cut = 0; /* where the last blank gap began */
        for (uint32_t i = x + 1U; i < limit && i - last <= MAX_GAP; ++i) {
            if (columns[i].end != 0U) {
                cut = (i - last > 1U) ? last : cut;
                last = i;
            }
        }
        if (last + 1U == limit && limit < end && cut > x) {
            last = cut;
        }
        if (!add_segment(b, (tit_segment){.word = word, .x = x, .width = last + 1U - x, .source = TIT_NONE})) {
            return false;
        }
        x = last + 1U;
    }
    return true;
}

static void turn_round(tit_batch *b, uint32_t first) {
    for (uint32_t i = first, k = b->count; i + 1U < k; ++i, --k) {
        const tit_segment s = b->segments[i];
        b->segments[i] = b->segments[k - 1U];
        b->segments[k - 1U] = s;
    }
}

/* Walks back over the cheapest plan and lists its segments from left to right. */
static bool list_segments(const tit_dictionary *d, const planner *p, tit_batch *b, const tit_word *w) {
    const tit_column *columns = d->words->columns + w->columns;
    const uint32_t word = (uint32_t)(w - d->words->words);
    const uint32_t start = b->count;
    uint32_t end = w->width;
    bool ok = true;
    while (ok && end > 0U) {
        tit_step_back step = p->closed[end];
        if (step.from != end) {
            if (columns[step.from].end != 0U) {
                ok = add_segment(b, (tit_segment){
                                        .word = word,
                                        .x = step.from,
                                        .width = end - step.from,
                                        .source = step.source,
                                    });
            }
            end = step.from;
            continue;
        }
        const uint32_t open_end = end;
        do { /* until the column that the piece begins with */
            step = p->open[end];
            end = step.from;
        } while (step.source == TIT_NONE);
        const uint32_t first = b->count;
        ok = add_new(b, word, columns, step.from, open_end);
        turn_round(b, first); /* because all of them are below */
    }
    turn_round(b, start);
    return ok;
}

uint32_t tit_word_end(const tit_dictionary *d, uint32_t glyph, bool *has_new) {
    const uint32_t word = d->words->glyphs[glyph].word;
    *has_new = false;
    for (; glyph < d->words->glyph_count && d->words->glyphs[glyph].word == word; ++glyph) {
        *has_new = *has_new || tit_is_new_glyph(d, glyph);
    }
    return glyph;
}

static void plan_batch(void *context, uint32_t worker, uint32_t index) {
    tit_dictionary *d = context;
    (void)worker;
    tit_batch *b = &d->batches[index];
    planner p = {0};
    bool ok = true;
    for (uint32_t i = b->first; ok && i < b->end;) {
        bool has_new = false;
        const uint32_t end = tit_word_end(d, i, &has_new);
        const tit_word *w = &d->words->words[d->words->glyphs[i].word];
        if (has_new) {
            tit_step_back *closed = tit_grow(p.closed, &p.closed_capacity, w->width + 1U, sizeof *closed);
            p.closed = (closed != NULL) ? closed : p.closed;
            tit_step_back *open = tit_grow(p.open, &p.open_capacity, w->width + 1U, sizeof *open);
            p.open = (open != NULL) ? open : p.open;
            ok = closed != NULL && open != NULL;
            if (ok) {
                plan_word(d, &p, w, i, end);
                ok = list_segments(d, &p, b, w);
            }
        }
        i = end;
    }
    tit_drop(p.closed);
    tit_drop(p.open);
    if (!ok) {
        atomic_store(&d->failed, true);
    }
}

/* Shares the glyphs out in batches that end with a word. */
static bool make_batches(tit_dictionary *d) {
    const tit_words *words = d->words;
    const uint32_t count = (uint32_t)words->glyph_count;
    d->batches = tit_new_zeroed((size_t)count / TIT_GLYPHS_AT_ONCE + 1U, sizeof *d->batches);
    for (uint32_t first = 0; d->batches != NULL && first < count;) {
        uint32_t end = (count - first > TIT_GLYPHS_AT_ONCE) ? first + TIT_GLYPHS_AT_ONCE : count;
        while (end < count && words->glyphs[end].word == words->glyphs[end - 1U].word) {
            end += 1U;
        }
        d->batches[d->batch_count++] = (tit_batch){.first = first, .end = end};
        first = end;
    }
    return d->batches != NULL;
}

bool tit_make_dictionary(tit_dictionary *d, tit_pool *pool, const tit_words *words) {
    d->words = words;
    if (!make_batches(d) || !find_entries(d)) {
        return false;
    }
    tit_pool_run(pool, d->batch_count, check_batch, d);
    if ((atomic_load(&d->has_lies) && !settle_lies(d)) || !link_columns(d)) {
        return false;
    }
    tit_pool_run(pool, d->batch_count, plan_batch, d);
    return !atomic_load(&d->failed);
}

void tit_free_dictionary(tit_dictionary *d) {
    for (uint32_t i = 0; d->batches != NULL && i < d->batch_count; ++i) {
        tit_drop(d->batches[i].segments);
    }
    tit_drop(d->batches);
    tit_drop(d->entry_of);
    tit_drop(d->entries);
    tit_drop(d->owners);
    tit_free_chains(&d->chains);
}
