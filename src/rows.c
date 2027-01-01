#include "rows.h"

#include "cpu.h"
#include "memory.h"

enum {
    AHEAD = 6, /* rows; pixels are looked at in too few places for the processor to load them by itself in time */
    LINE = 64, /* bytes that are loaded together */
    USUAL_MARKS = 12, /* in a row of dense text */
};

typedef struct region_span {
    uint32_t x;
    uint32_t end;
    uint32_t region;
} region_span;

/* Where a row changes, each list from left to right. */
typedef struct row_changes {
    uint32_t *starts; /* of marks */
    uint32_t *ends;
    uint32_t *colours; /* pixels of ground unlike those to their left, which are ground too */
} row_changes;

typedef struct row_reader {
    const uint8_t *ahead; /* a row some way below, or this one near the end of the picture */
    size_t ahead_bytes; /* that belong to a word of the maps there */
    tit_band *band;
    const tit_view *view;
    const uint64_t *like_left;
    const uint64_t *ground;
    size_t words; /* in a row of the maps */
    uint32_t y;
    uint32_t colour; /* of the ground so far */
    uint32_t steps;
    uint32_t marks;
    uint32_t row_marks; /* before this row */
    const tit_regions *regions;
    const tit_grid *grid;
    region_span *spans; /* where this row crosses regions, from left to right */
    uint32_t span_count;
    uint32_t span; /* the first that does not end before the marks still to come */
    uint32_t spans_end; /* the row where other regions are crossed */
    row_changes changes;
} row_reader;

/* How many pixels up to 64 before or behind this one are like it. */
static uint32_t run_before(const uint64_t *like_left, uint32_t x) {
    const uint32_t bit = x % 64U;
    /* Those of this pixel and the ones before it, this one's on top. */
    uint64_t links = like_left[x / 64U] << (63U - bit);
    if (bit < 63U && x >= 64U) {
        links |= like_left[x / 64U - 1U] >> (bit + 1U);
    }
    return (links == ~UINT64_C(0)) ? 64U : (uint32_t)__builtin_clzll(~links);
}

static uint32_t run_behind(const uint64_t *like_left, uint32_t x, size_t words, uint32_t width) {
    const uint32_t bit = (x + 1U) % 64U;
    const size_t word = (x + 1U) / 64U;
    uint64_t links = (word < words) ? like_left[word] >> bit : 0U;
    if (bit > 0U && word + 1U < words) {
        links |= like_left[word + 1U] << (64U - bit);
    }
    const uint32_t length = (links == ~UINT64_C(0)) ? 64U : (uint32_t)__builtin_ctzll(~links);
    return (length < width - 1U - x) ? length : width - 1U - x; /* the maps go on behind the last pixel */
}

static void add_step(row_reader *r, uint32_t x, uint32_t colour) {
    if (x == 0U || colour != r->colour) {
        r->band->steps[r->steps++] = (tit_step){.x = x, .colour = colour};
        r->colour = colour;
    }
}

static uint32_t find_root(uint32_t *parents, uint32_t i) {
    while (parents[i] != i) {
        parents[i] = parents[parents[i]];
        i = parents[i];
    }
    return i;
}

/* The colour that the ground has behind a mark: that of the side which is even for longer. */
static uint32_t base_of(const row_reader *r, uint32_t x, uint32_t end) {
    const uint32_t width = r->view->width;
    const tit_band *band = r->band;
    const bool at_region =
        r->marks > r->row_marks && band->marks[r->marks - 1U].region != 0U && band->marks[r->marks - 1U].end == x;
    const bool alone = x == 0U || at_region;
    if (end == width) {
        return alone ? r->view->ignored : r->colour;
    }
    const uint32_t behind = tit_view_pixel(r->view, end, r->y);
    if (alone || behind == r->colour) {
        return behind;
    }
    const bool longer = run_behind(r->like_left, end, r->words, width) > run_before(r->like_left, x - 1U);
    return longer ? behind : r->colour;
}

/* Adds a mark or lengthens the one before it. steps_before tells how many steps there were behind that one. */
static inline void put_mark(row_reader *r, const tit_mark *mark, uint32_t steps_before) {
    tit_band *band = r->band;
    if (r->marks > r->row_marks && steps_before == r->steps) {
        tit_mark *last = &band->marks[r->marks - 1U];
        if (mark->x - last->end <= TIT_MARK_REACH && mark->region == 0U && last->region == 0U &&
            band->steps[r->steps - 1U].x <= last->x) {
            last->end = mark->end;
            last->ink += mark->ink;
            return;
        }
    }
    band->parents[r->marks] = r->marks;
    band->marks[r->marks++] = *mark;
}

static void add_mark(row_reader *r, uint32_t x, uint32_t end, uint32_t region) {
    const uint32_t steps_before = r->steps;
    const uint32_t base = (region != 0U) ? (TIT_REGION_BASE | r->view->ignored) : base_of(r, x, end);
    add_step(r, x, base);
    put_mark(r, &(tit_mark){.x = x, .end = end, .base = base, .ink = end - x, .region = region}, steps_before);
}

/* Adds a stretch without ground, cut where it goes into a region or out of one. */
static void add_marks(row_reader *r, uint32_t x, uint32_t end) {
    for (; r->span < r->span_count && r->spans[r->span].x < end; ++r->span) {
        const region_span span = r->spans[r->span];
        if (span.end <= x) {
            continue;
        }
        if (x < span.x) {
            add_mark(r, x, span.x, 0U);
        }
        add_mark(r, span.x, span.end, span.region);
        x = span.end;
    }
    if (x < end) {
        add_mark(r, x, end, 0U);
    }
}

static void find_spans(row_reader *r) {
    r->span = 0;
    if (r->y < r->spans_end) {
        return;
    }
    r->span_count = 0;
    r->spans_end = r->view->height;
    for (uint32_t i = 0; i < r->regions->count; ++i) {
        const tit_region *from = &r->regions->items[i];
        const uint32_t change = (r->y < from->y) ? from->y : from->y + from->height;
        if (r->y < change && change < r->spans_end) {
            r->spans_end = change;
        }
        if (r->y < from->y || r->y >= from->y + from->height) {
            continue;
        }
        uint32_t at = r->span_count++;
        for (; at > 0U && r->spans[at - 1U].x > from->x; --at) {
            r->spans[at] = r->spans[at - 1U];
        }
        r->spans[at] = (region_span){.x = from->x, .end = from->x + from->width, .region = i + 1U};
    }
}

/* Adds the places of the bits that are set to a list, which has room for those of all 64. */
static inline __attribute__((always_inline)) uint32_t *list_bits(uint32_t *to, uint64_t bits, uint32_t first) {
    uint32_t *const end = to + __builtin_popcountll(bits);
    for (; to < end; to += 4) { /* a few at once, whether there are as many or not */
        for (uint32_t i = 0; i < 4U; ++i) {
            to[i] = first + (uint32_t)__builtin_ctzll(bits | UINT64_C(1) << 63U);
            bits &= bits - 1U;
        }
    }
    return end;
}

/* Lists the changes of a row, each list with an end that no column reaches, and returns how many marks there are. */
static inline __attribute__((always_inline)) uint32_t find_changes(const row_reader *r) {
    const row_changes *c = &r->changes;
    uint32_t *starts = c->starts;
    uint32_t *ends = c->ends;
    uint32_t *colours = c->colours;
    uint64_t was_ground = 1U;
    for (size_t i = 0; i < r->words; ++i) {
        const uint64_t ground = r->ground[i];
        const uint64_t like_left = r->like_left[i];
        if ((ground & like_left & (was_ground | ~UINT64_C(1))) == ~UINT64_C(0)) {
            continue;
        }
        for (size_t k = 0; k < r->ahead_bytes; k += LINE) { /* what is needed in a few rows, most likely */
            __builtin_prefetch(r->ahead + i * r->ahead_bytes + k);
        }
        const uint64_t before = ground << 1U | was_ground;
        const uint32_t first = (uint32_t)i * 64U;
        was_ground = ground >> 63U;
        starts = list_bits(starts, before & ~ground, first);
        ends = list_bits(ends, ground & ~before, first);
        colours = list_bits(colours, ground & before & ~like_left, first);
    }
    *ends = r->view->width; /* of a mark at the edge */
    *colours = UINT32_MAX;
    return (uint32_t)(starts - c->starts);
}

#if TIT_X86
TIT_AVX2 static uint32_t find_changes_avx2(const row_reader *r) {
    return find_changes(r);
}
#endif

static uint32_t list_changes(const row_reader *r) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return find_changes_avx2(r);
    }
#endif
    return find_changes(r);
}

/* Adds the steps and marks of a row without regions or a grid. */
static void read_row(row_reader *r) {
    const row_changes *c = &r->changes;
    const uint32_t width = r->view->width;
    const uint32_t *colours = c->colours;
    const uint32_t count = list_changes(r);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t x = c->starts[i];
        const uint32_t end = c->ends[i];
        for (; *colours < x; ++colours) {
            add_step(r, *colours, tit_view_pixel(r->view, *colours, r->y));
        }
        if (x == 0U || end >= width) {
            add_mark(r, x, (end < width) ? end : width, 0U);
            if (end < width) {
                add_step(r, end, tit_view_pixel(r->view, end, r->y));
            }
            continue;
        }
        const uint32_t behind = tit_view_pixel(r->view, end, r->y);
        if (behind == r->colour) {
            put_mark(r, &(tit_mark){.x = x, .end = end, .base = behind, .ink = end - x}, r->steps);
        } else {
            add_mark(r, x, end, 0U);
            add_step(r, end, behind);
        }
    }
    for (; *colours < width; ++colours) {
        add_step(r, *colours, tit_view_pixel(r->view, *colours, r->y));
    }
}

/* The same for any row, change by change. */
static void read_mixed_row(row_reader *r) {
    const uint32_t width = r->view->width;
    uint32_t mark_start = UINT32_MAX;
    uint64_t was_ground = 1U;
    for (size_t i = 0; i < r->words; ++i) {
        const uint64_t ground = r->ground[i];
        const uint64_t edges = ground ^ (ground << 1U | was_ground);
        uint64_t events = edges | (ground & ~r->like_left[i]);
        was_ground = ground >> 63U;
        for (; events != 0U; events &= events - 1U) {
            const uint32_t bit = (uint32_t)__builtin_ctzll(events);
            const uint32_t x = (uint32_t)i * 64U + bit;
            if (x >= width) {
                break;
            }
            if ((ground >> bit & 1U) == 0U) {
                mark_start = x;
                continue;
            }
            if (mark_start != UINT32_MAX) {
                add_marks(r, mark_start, x);
                mark_start = UINT32_MAX;
            }
            uint32_t colour = 0;
            if (!tit_grid_begins(r->grid, x, r->y, &colour)) {
                colour = tit_view_pixel(r->view, x, r->y);
            }
            add_step(r, x, colour);
        }
    }
    if (mark_start != UINT32_MAX) {
        add_marks(r, mark_start, width);
    }
}

/* Joins the marks of a row, which stand alone so far, with those above that they touch, corners included. */
static void join_rows(tit_band *band, uint32_t above, uint32_t here, uint32_t end) {
    const tit_mark *marks = band->marks;
    uint32_t *parents = band->parents;
    uint32_t up = above;
    for (uint32_t i = here; i < end; ++i) {
        const tit_mark *mark = &marks[i];
        while (up < here && marks[up].end < mark->x) {
            up += 1U;
        }
        uint32_t root = i;
        for (uint32_t k = up; k < here && marks[k].x <= mark->end; ++k) {
            const uint32_t other = find_root(parents, k);
            if (marks[k].region == mark->region && other != root) {
                const uint32_t first = (other < root) ? other : root;
                parents[(other < root) ? root : other] = first;
                root = first;
            }
        }
    }
}

/* Makes room for the most that one more row can hold. */
static bool reserve_row(tit_band *band, size_t steps, size_t marks, size_t width) {
    tit_step *more_steps = tit_grow(band->steps, &band->step_capacity, steps + 2U * (width + 1U), sizeof *more_steps);
    if (more_steps == NULL) {
        return false;
    }
    band->steps = more_steps;
    tit_mark *more_marks = tit_grow(band->marks, &band->mark_capacity, marks + width + 1U, sizeof *more_marks);
    if (more_marks == NULL) {
        return false;
    }
    band->marks = more_marks;
    uint32_t *parents = tit_grow(band->parents, &band->parent_capacity, marks + width + 1U, sizeof *parents);
    if (parents == NULL) {
        return false;
    }
    band->parents = parents;
    return true;
}

bool tit_read_band(tit_band *band, const tit_view *view, const tit_maps *maps, const tit_regions *regions,
                   const tit_grid *grid) {
    band->step_ends = tit_new(band->rows * sizeof *band->step_ends);
    band->mark_ends = tit_new(band->rows * sizeof *band->mark_ends);
    region_span *spans = tit_new((regions->count + 1U) * sizeof *spans);
    /* In each list one change for every second pixel, but for colours, and what is written beyond the end. */
    const size_t half = view->width / 2U + 8U;
    uint32_t *changes = tit_new((2U * half + view->width + 8U) * sizeof *changes);
    if (band->step_ends == NULL || band->mark_ends == NULL || spans == NULL || changes == NULL) {
        tit_drop(spans);
        tit_drop(changes);
        return false;
    }
    row_reader r = {
        .band = band,
        .view = view,
        .regions = regions,
        .grid = grid,
        .spans = spans,
        .words = maps->words,
        .ahead_bytes = 64U * (size_t)view->bytes,
        .changes = {.starts = changes, .ends = changes + half, .colours = changes + 2U * half},
    };
    bool ok = reserve_row(band, 0U, (size_t)band->rows * USUAL_MARKS, view->width);
    for (uint32_t row = 0; ok && row < band->rows; ++row) {
        ok = reserve_row(band, r.steps, r.marks, view->width);
        if (!ok) {
            break;
        }
        const uint32_t marks_above = (row > 0U) ? tit_band_marks(band, row - 1U) : 0U;
        r.row_marks = r.marks;
        r.y = band->first + row;
        r.ahead = view->pixels + ((view->height - r.y > AHEAD) ? r.y + AHEAD : r.y) * view->stride;
        r.like_left = maps->like_left + r.y * maps->words;
        r.ground = maps->ground + r.y * maps->words;
        r.colour = (row > 0U) ? band->steps[tit_band_steps(band, row - 1U)].colour : 0U;
        find_spans(&r);
        if (r.span_count > 0U || grid->is_taken) {
            read_mixed_row(&r);
        } else {
            read_row(&r);
        }
        band->step_ends[row] = r.steps;
        band->mark_ends[row] = r.marks;
        join_rows(band, marks_above, r.row_marks, r.marks);
    }
    tit_drop(spans);
    tit_drop(changes);
    return ok;
}

void tit_free_band(tit_band *band) {
    tit_drop(band->step_ends);
    tit_drop(band->mark_ends);
    tit_drop(band->steps);
    tit_drop(band->marks);
    tit_drop(band->parents);
}
