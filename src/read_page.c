#include "read_page.h"

#include <pthread.h>

#include "read_ground.h"

enum {
    BAND = 32, /* rows that patches are put on at once, while these are in the cache */
    STRIP_BYTES = 1 << 19, /* after so many, a strip ends with a band */
    LAYERS = 2, /* the page, and what is added to it */
    LAST_PIECE = 63, /* and those behind it share a bit */
    AHEAD = 64, /* strips that are looked at for a better one than the first that will do */
};

typedef struct strip {
    uint32_t top; /* on the frame */
    uint32_t bottom; /* the row behind */
    bool is_taken; /* guarded by the lock */
} strip;

/* A row of groups. */
typedef struct ground_row {
    uint32_t to_read; /* groups that are not finished */
    uint32_t to_paint; /* strips that need it */
} ground_row;

typedef struct page_job {
    const tit_page *page;
    tit_guard *guard;
    strip *strips;
    uint32_t *tops; /* of the strips */
    uint32_t strip_count;
    uint32_t *first; /* for each band, and one more, where its part of the next list starts */
    uint32_t *patches; /* those that touch each band, in their order */
    uint64_t *needs; /* for each band the set of the pieces that its patches need */
    uint64_t *needs_of_sources; /* the same for each source of patches */
    tit_ground *grounds; /* those of all layers for each group */
    uint32_t *order; /* in which grounds are read: rows by rows, and within them the longest first */
    ground_row *rows; /* of groups in the area */
    uint32_t first_column; /* of the groups in the area */
    uint32_t columns;
    uint32_t first_row;
    uint32_t row_count;
    uint32_t layers;
    pthread_mutex_t lock; /* guards what follows, and what rows holds */
    pthread_cond_t wake;
    uint32_t next_piece; /* of what comes before patches */
    uint32_t done_pieces; /* all before this one are done */
    uint64_t done; /* the set of the pieces that are */
    bool is_alone;
    bool sorts; /* a thread sorts the patches, or has done so */
    bool has_sorted;
    uint32_t next_ground; /* in that order */
    uint32_t next_strip; /* all before it are taken */
    uint32_t rows_read; /* all rows of groups before this one are finished */
} page_job;

/* The first patch from i on that is in a set, which has a bit for each; null has them all. */
static inline uint32_t next_patch(const uint64_t *set, uint32_t i, uint32_t count) {
    while (set != NULL && i < count) {
        const uint64_t rest = set[i / 64U] >> (i % 64U);
        if (rest != 0U) {
            return i + (uint32_t)__builtin_ctzll(rest);
        }
        i = (i | 63U) + 1U;
    }
    return i;
}

/* Finds the patches that touch the groups in the area. Null when memory runs out. */
static uint64_t *find_patches(const page_job *job) {
    const tit_read_frame *frame = job->page->direct->frame;
    const tit_patches *p = &frame->patches;
    uint64_t *set = tit_guard_calloc(job->guard, p->count / 64U + 1U, sizeof *set);
    for (uint32_t y = 0; set != NULL && y < job->row_count; ++y) {
        const uint32_t group = (job->first_row + y) * frame->header.columns + job->first_column;
        for (uint32_t i = p->first[group]; i < p->first[group + job->columns]; ++i) {
            set[p->touching[i] / 64U] |= UINT64_C(1) << (p->touching[i] % 64U);
        }
    }
    return set;
}

/* The bands of the area that a patch lies on, up to but without end. */
typedef struct band_range {
    uint32_t first;
    uint32_t end;
    uint64_t pixels; /* of the patch */
} band_range;

static inline band_range bands_of_patch(const tit_patches *p, uint32_t patch, tit_area area) {
    const tit_area a = tit_patch_on(&p->items[patch], &p->sources[p->items[patch].source], area);
    if (tit_area_is_empty(a)) {
        return (band_range){0};
    }
    return (band_range){
        .first = (a.top - area.top) / BAND,
        .end = (a.top + a.height - 1U - area.top) / BAND + 1U,
        .pixels = (uint64_t)a.width * a.height,
    };
}

/* Sorts the patches of a set, or all if it is null, to bands of rows, and counts them first. */
static titellus_status sort_to_bands(page_job *job, const uint64_t *set) {
    tit_guard *guard = job->guard;
    const tit_patches *p = &job->page->direct->frame->patches;
    const tit_area area = job->page->area;
    const uint32_t bands = tit_divide_up(area.height, BAND);
    uint32_t *first = tit_guard_calloc(guard, (size_t)bands + 2U, sizeof *first);
    job->needs = tit_guard_calloc(guard, bands, sizeof *job->needs);
    job->needs_of_sources = tit_guard_alloc(guard, (size_t)p->source_count + 1U, sizeof *job->needs_of_sources);
    job->first = first;
    if (first == NULL || job->needs == NULL || job->needs_of_sources == NULL) {
        return tit_guard_status(guard);
    }
    const tit_page_pieces *pieces = &job->page->pieces;
    for (uint32_t i = 0; i < p->source_count; ++i) {
        job->needs_of_sources[i] = pieces->needs(pieces->context, &p->sources[i]);
    }
    uint64_t work = 0;
    uint64_t total = 0;
    for (uint32_t i = next_patch(set, 0U, p->count); i < p->count; i = next_patch(set, i + 1U, p->count)) {
        const band_range r = bands_of_patch(p, i, area);
        work += r.pixels;
        total += r.end - r.first;
        for (uint32_t b = r.first; b < r.end; ++b) {
            first[b + 2U] += 1U;
        }
    }
    if (total > UINT32_MAX) {
        return tit_guard_fail(guard, TITELLUS_TOO_LARGE);
    }
    if (!tit_guard_spend(guard, work)) {
        return tit_guard_status(guard);
    }
    for (uint32_t b = 1; b < bands; ++b) {
        first[b + 1U] += first[b];
    }
    job->patches = tit_guard_alloc(guard, (size_t)total + 1U, sizeof *job->patches);
    if (job->patches == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = next_patch(set, 0U, p->count); i < p->count; i = next_patch(set, i + 1U, p->count)) {
        const band_range r = bands_of_patch(p, i, area);
        for (uint32_t b = r.first; b < r.end; ++b) {
            job->patches[first[b + 1U]++] = i;
            job->needs[b] |= job->needs_of_sources[p->items[i].source];
        }
    }
    return TITELLUS_OK;
}

static titellus_status sort_patches(page_job *job) {
    const tit_read_frame *frame = job->page->direct->frame;
    const tit_area area = job->page->area;
    if (frame->patches.count == 0U) {
        return TITELLUS_OK;
    }
    if (area.width == frame->header.width && area.height == frame->header.height) {
        return sort_to_bands(job, NULL);
    }
    uint64_t *set = find_patches(job);
    const titellus_status status = (set != NULL) ? sort_to_bands(job, set) : tit_guard_status(job->guard);
    tit_guard_free(job->guard, set);
    return status;
}

static uint8_t *output_at(const page_job *job, uint32_t y) {
    const tit_direct *d = job->page->direct;
    const tit_frame_header *f = &d->frame->header;
    const tit_output *o = d->output;
    return o->origin + ((int64_t)job->page->area.left + f->left - o->area.left) * o->step_x +
           ((int64_t)y + f->top - o->area.top) * o->step_y;
}

static uint32_t row_of(const page_job *job, uint32_t y) {
    return y / job->page->direct->frame->header.group_dim - job->first_row;
}

/* The row of the output that a row of the frame falls on. */
static uint32_t output_row(const page_job *job, uint32_t y) {
    const tit_direct *d = job->page->direct;
    return (uint32_t)((int64_t)y + d->frame->header.top - d->output->area.top);
}

/* The first row behind the bytes that a strip has at least, where a band ends. */
static uint32_t end_of_strip(const page_job *job, uint32_t top, uint64_t row_bytes) {
    const uint64_t rows = STRIP_BYTES / (row_bytes + 1U) + 1U;
    return top + (uint32_t)rows + BAND - 1U - (top - job->page->area.top + (uint32_t)rows - 1U) % BAND;
}

/*
 * Lets strips begin where a new page of memory does, and after some bands. A thread that works alone gains nothing by
 * that, and takes the rows of groups one by one. The room for the list is the same in both cases, wherever the memory
 * lies.
 */
static titellus_status cut_strips(page_job *job, bool is_alone) {
    const tit_area area = job->page->area;
    const uint32_t bottom = area.top + area.height;
    const int64_t step = job->page->direct->output->step_y;
    const uint64_t bytes = (uint64_t)((step < 0) ? -step : step) * area.height;
    const size_t room = 2U * (size_t)(bytes / STRIP_BYTES) + job->row_count + 2U;
    job->strips = tit_guard_alloc(job->guard, room, sizeof *job->strips);
    job->tops = tit_guard_alloc(job->guard, room, sizeof *job->tops);
    if (job->strips == NULL || job->tops == NULL) {
        return tit_guard_status(job->guard);
    }
    uint32_t last = 0;
    uint32_t end = area.top;
    for (uint32_t y = area.top; y < bottom; ++y) {
        const uint32_t piece = is_alone ? row_of(job, y) : tit_touch_page(job->page->touch, output_row(job, y));
        if (y > area.top && piece == last && (is_alone || y < end)) {
            continue;
        }
        last = piece;
        end = end_of_strip(job, y, bytes / area.height);
        if (job->strip_count > 0U) {
            job->strips[job->strip_count - 1U].bottom = y;
        }
        job->tops[job->strip_count] = y;
        job->strips[job->strip_count++] = (strip){.top = y, .bottom = bottom};
    }
    return TITELLUS_OK;
}

static const tit_direct *layer_of(const page_job *job, uint32_t layer) {
    return (layer == 0U) ? job->page->direct : job->page->below;
}

/* Grounds count by layers within columns within rows. */
static uint32_t group_of_ground(const page_job *job, uint32_t index) {
    const uint32_t place = index / job->layers;
    return (job->first_row + place / job->columns) * job->page->direct->frame->header.columns + job->first_column +
           place % job->columns;
}

static uint64_t cost_of_ground(const page_job *job, uint32_t index) {
    return job->page->pieces.cost_of_ground(layer_of(job, index % job->layers)->frame, group_of_ground(job, index));
}

static void order_grounds(page_job *job) {
    const uint32_t row = job->columns * job->layers;
    for (uint32_t i = 0; i < job->row_count * row; ++i) {
        const uint64_t cost = cost_of_ground(job, i);
        uint32_t at = i;
        for (; at % row != 0U && cost_of_ground(job, job->order[at - 1U]) < cost; --at) {
            job->order[at] = job->order[at - 1U];
        }
        job->order[at] = i;
    }
}

static titellus_status open_job(page_job *job, bool is_alone) {
    const tit_page *page = job->page;
    const uint32_t dim = page->direct->frame->header.group_dim;
    const tit_area a = page->area;
    job->first_column = a.left / dim;
    job->columns = (a.left + a.width - 1U) / dim - job->first_column + 1U;
    job->first_row = a.top / dim;
    job->row_count = (a.top + a.height - 1U) / dim - job->first_row + 1U;
    job->layers = (page->below != NULL) ? LAYERS : 1U;
    job->is_alone = is_alone;
    for (uint32_t i = page->pieces.count; i <= LAST_PIECE; ++i) {
        job->done |= UINT64_C(1) << i; /* there are none for these bits */
    }
    job->rows = tit_guard_calloc(job->guard, job->row_count, sizeof *job->rows);
    job->grounds = tit_guard_calloc(job->guard, (size_t)job->row_count * job->columns * job->layers, //
                                    sizeof *job->grounds);
    job->order = tit_guard_alloc(job->guard, (size_t)job->row_count * job->columns * job->layers, sizeof *job->order);
    if (job->rows == NULL || job->grounds == NULL || job->order == NULL) {
        return tit_guard_status(job->guard);
    }
    order_grounds(job);
    const titellus_status status = cut_strips(job, is_alone);
    if (status != TITELLUS_OK) {
        return status;
    }
    for (uint32_t i = 0; i < job->row_count; ++i) {
        job->rows[i].to_read = job->columns * job->layers;
    }
    for (uint32_t i = 0; i < job->strip_count; ++i) {
        for (uint32_t r = row_of(job, job->strips[i].top); r <= row_of(job, job->strips[i].bottom - 1U); ++r) {
            job->rows[r].to_paint += 1U;
        }
    }
    return TITELLUS_OK;
}

static void close_job(page_job *job) {
    tit_guard *guard = job->guard;
    for (size_t i = 0; job->grounds != NULL && i < (size_t)job->row_count * job->columns * job->layers; ++i) {
        tit_ground_close(guard, &job->grounds[i]);
    }
    tit_guard_free(guard, job->grounds);
    tit_guard_free(guard, job->order);
    tit_guard_free(guard, job->rows);
    tit_guard_free(guard, job->strips);
    tit_guard_free(guard, job->tops);
    tit_guard_free(guard, job->first);
    tit_guard_free(guard, job->patches);
    tit_guard_free(guard, job->needs);
    tit_guard_free(guard, job->needs_of_sources);
}

static bool read_ground(page_job *job, uint32_t index) {
    const tit_direct *d = layer_of(job, index % job->layers);
    const uint32_t group = group_of_ground(job, index);
    const tit_area part = tit_area_meet(job->page->area, tit_area_of_group(&d->frame->header, group));
    bool fits = false;
    const titellus_status status =
        tit_ground_read(d, group, part, job->tops, job->strip_count, &job->grounds[index], &fits);
    if (status != TITELLUS_OK) {
        tit_guard_fail(job->guard, status);
    }
    return fits;
}

/* The way through the changes of the grounds that lie beside each other in one layer. */
typedef struct painter {
    const page_job *job;
    uint32_t layer;
    uint32_t *next; /* for each column, the next change */
    uint32_t due; /* the first row that any of them can be on */
    uint8_t *line; /* the pixels of a row */
} painter;

static const tit_ground *ground_at(const painter *p, uint32_t row, uint32_t column) {
    const page_job *job = p->job;
    return &job->grounds[((size_t)row * job->columns + column) * job->layers + p->layer];
}

static void start_painter(painter *p, uint32_t y) {
    p->due = y;
    for (uint32_t c = 0; c < p->job->columns; ++c) {
        p->next[c] = tit_ground_find(ground_at(p, row_of(p->job, y), c), y);
    }
}

/* Brings the line from the row above y to y. */
static void renew_line(painter *p, uint32_t y) {
    const page_job *job = p->job;
    const uint32_t row = row_of(job, y);
    if (y % job->page->direct->frame->header.group_dim == 0U) {
        memset(p->next, 0, job->columns * sizeof *p->next);
        p->due = y;
    }
    if (y < p->due) {
        return;
    }
    p->due = UINT32_MAX;
    for (uint32_t c = 0; c < job->columns; ++c) {
        const tit_ground *g = ground_at(p, row, c);
        if (p->next[c] < g->count && g->changes[p->next[c]].y == y) {
            const tit_ground_change *change = &g->changes[p->next[c]++];
            const size_t left =
                (size_t)(g->part.left - job->page->area.left) * (size_t)job->page->direct->output->step_x;
            memcpy(p->line + left + change->from, change->pixels, change->bytes);
        }
        if (p->next[c] < g->count && g->changes[p->next[c]].y < p->due) {
            p->due = g->changes[p->next[c]].y;
        }
    }
}

/* Paints some rows that lie in one band. False when the frame has to be drawn in another way. */
static bool paint_rows(painter *painters, uint32_t top, uint32_t bottom) {
    const page_job *job = painters->job;
    const tit_page *page = job->page;
    const tit_direct *d = page->direct;
    const size_t bytes = (size_t)page->area.width * (size_t)d->output->step_x;
    uint8_t *origin = output_at(job, top);
    for (uint32_t y = top; y < bottom; ++y) {
        renew_line(&painters[0], y);
        memcpy(origin + (ptrdiff_t)(y - top) * d->output->step_y, painters[0].line, bytes);
    }
    bool fits = true;
    if (job->first != NULL) {
        const uint32_t band = (top - page->area.top) / BAND;
        const tit_area area = {.left = page->area.left, .top = top, .width = page->area.width, .height = bottom - top};
        for (uint32_t i = job->first[band]; i < job->first[band + 1U] && fits; ++i) {
            fits = tit_direct_put_patch(d, &d->frame->patches.items[job->patches[i]], area, origin);
        }
    }
    for (uint32_t y = top; y < bottom && page->below != NULL; ++y) {
        renew_line(&painters[1], y);
        fits =
            tit_direct_add_row(d, painters[1].line, bytes, origin + (ptrdiff_t)(y - top) * d->output->step_y) && fits;
    }
    return fits;
}

static bool paint_strip(const page_job *job, const strip *s) {
    tit_guard *guard = job->guard;
    const tit_page *page = job->page;
    const size_t bytes = (size_t)page->area.width * (size_t)page->direct->output->step_x;
    painter painters[LAYERS];
    bool is_ready = true;
    for (uint32_t i = 0; i < job->layers; ++i) {
        painters[i] = (painter){
            .job = job,
            .layer = i,
            .next = tit_guard_calloc(guard, job->columns, sizeof *painters[i].next),
            .line = tit_guard_alloc(guard, bytes, 1U),
        };
        is_ready = is_ready && painters[i].next != NULL && painters[i].line != NULL;
        if (is_ready) {
            start_painter(&painters[i], s->top);
        }
    }
    bool fits = is_ready && tit_guard_spend(guard, 0U);
    for (uint32_t y = s->top; y < s->bottom && fits;) {
        const uint32_t end = y + BAND - (y - page->area.top) % BAND;
        const uint32_t bottom = (end < s->bottom) ? end : s->bottom;
        fits = paint_rows(painters, y, bottom);
        y = bottom;
    }
    for (uint32_t i = 0; i < job->layers; ++i) {
        tit_guard_free(guard, painters[i].next);
        tit_guard_free(guard, painters[i].line);
    }
    return fits;
}

static bool is_over(const page_job *job) {
    return *job->page->failed || tit_guard_status(job->guard) != TITELLUS_OK;
}

/* Looks which pieces are done by now. */
static void note_pieces(page_job *job) {
    const tit_page_pieces *pieces = &job->page->pieces;
    while (job->done_pieces < pieces->count && pieces->is_done(pieces->context, job->done_pieces)) {
        job->done_pieces += 1U;
    }
    for (uint32_t i = 0; i < job->next_piece && i < LAST_PIECE; ++i) {
        job->done |= (i < job->done_pieces || pieces->is_done(pieces->context, i)) ? tit_page_piece(i) : 0U;
    }
    job->done |= (job->done_pieces == pieces->count) ? tit_page_piece(LAST_PIECE) : 0U;
}

/* These are called with the lock held, and let go of it while they work. What makes strips ready wakes the others. */
static void do_piece(page_job *job, uint32_t worker) {
    const uint32_t index = job->next_piece++;
    pthread_mutex_unlock(&job->lock);
    job->page->pieces.run(job->page->pieces.context, worker, index);
    pthread_mutex_lock(&job->lock);
    note_pieces(job);
    pthread_cond_broadcast(&job->wake);
}

static void do_sort(page_job *job) {
    job->sorts = true;
    pthread_mutex_unlock(&job->lock);
    const titellus_status status = sort_patches(job);
    if (status != TITELLUS_OK) {
        tit_guard_fail(job->guard, status);
    }
    pthread_mutex_lock(&job->lock);
    job->has_sorted = true;
    pthread_cond_broadcast(&job->wake);
}

static void do_ground(page_job *job) {
    const uint32_t index = job->order[job->next_ground++];
    pthread_mutex_unlock(&job->lock);
    const bool fits = read_ground(job, index);
    pthread_mutex_lock(&job->lock);
    if (!fits) {
        *job->page->failed = true;
    }
    job->rows[index / job->layers / job->columns].to_read -= 1U;
    while (job->rows_read < job->row_count && job->rows[job->rows_read].to_read == 0U) {
        job->rows_read += 1U;
        pthread_cond_broadcast(&job->wake);
    }
}

/* Whether the sheets are there that patches on a strip are taken from. */
static bool has_sheets(const page_job *job, const strip *s) {
    uint64_t needs = 0;
    const uint32_t top = job->page->area.top;
    for (uint32_t b = (s->top - top) / BAND; job->needs != NULL && b <= (s->bottom - 1U - top) / BAND; ++b) {
        needs |= job->needs[b];
    }
    return (needs & ~job->done) == 0U;
}

static tit_page_state state_of_strip(const page_job *job, const strip *s) {
    return tit_touch_state(job->page->touch, output_row(job, s->top), output_row(job, s->bottom - 1U) + 1U);
}

/*
 * The first strip that can be painted, or null. One whose memory is there goes before one that has to touch it, and one
 * that would have to wait for the thread that does so is only given when may_wait allows it.
 */
static strip *find_strip(page_job *job, bool may_wait) {
    strip *found[TIT_PAGE_READY] = {NULL};
    uint32_t end = job->strip_count;
    while (job->next_strip < job->strip_count && job->strips[job->next_strip].is_taken) {
        job->next_strip += 1U;
    }
    for (uint32_t i = job->next_strip; i < end && job->has_sorted; ++i) {
        strip *s = &job->strips[i];
        if (row_of(job, s->bottom - 1U) >= job->rows_read) {
            break;
        }
        if (s->is_taken || !has_sheets(job, s)) {
            continue;
        }
        const tit_page_state state = state_of_strip(job, s);
        if (state == TIT_PAGE_READY) {
            return s;
        }
        found[state] = (found[state] == NULL) ? s : found[state];
        end = (end > i + AHEAD) ? i + AHEAD : end;
    }
    return (found[TIT_PAGE_NEW] != NULL || !may_wait) ? found[TIT_PAGE_NEW] : found[TIT_PAGE_BUSY];
}

static void do_strip(page_job *job, strip *s) {
    s->is_taken = true;
    pthread_mutex_unlock(&job->lock);
    tit_touch_rows(job->page->touch, output_row(job, s->top), output_row(job, s->bottom - 1U) + 1U);
    const bool fits = paint_strip(job, s);
    pthread_mutex_lock(&job->lock);
    if (!fits) {
        *job->page->failed = true;
    }
    for (uint32_t r = row_of(job, s->top); r <= row_of(job, s->bottom - 1U); ++r) {
        job->rows[r].to_paint -= 1U;
        for (uint32_t i = 0; job->rows[r].to_paint == 0U && i < job->columns * job->layers; ++i) {
            tit_ground_close(job->guard, &job->grounds[(size_t)r * job->columns * job->layers + i]);
        }
    }
}

/* A thread without other work can see to new memory in advance. False when there is none, or another does it. */
static bool do_touch(page_job *job) {
    pthread_mutex_unlock(&job->lock);
    const bool was_new = tit_touch_next(job->page->touch);
    pthread_mutex_lock(&job->lock);
    return was_new;
}

static bool is_piece_longer(const page_job *job) {
    const tit_page_pieces *pieces = &job->page->pieces;
    return pieces->cost(pieces->context, job->next_piece) >= cost_of_ground(job, job->order[job->next_ground]);
}

/* Each thread does what comes next until all strips are taken, and those that can be painted come first. */
static void help_with_page(void *context, uint32_t worker, uint32_t index) {
    page_job *job = context;
    bool may_touch = true;
    (void)index;
    pthread_mutex_lock(&job->lock);
    while (!is_over(job)) {
        const bool has_pieces = job->next_piece < job->page->pieces.count;
        const bool has_grounds = job->next_ground < job->row_count * job->columns * job->layers;
        strip *s = find_strip(job, !has_pieces && !has_grounds);
        if (job->next_strip == job->strip_count) {
            break;
        }
        if (s != NULL) {
            do_strip(job, s);
        } else if (!job->sorts) {
            do_sort(job);
        } else if (has_pieces && (!has_grounds || job->is_alone || is_piece_longer(job))) {
            do_piece(job, worker);
        } else if (has_grounds) {
            do_ground(job);
        } else if (may_touch) {
            may_touch = do_touch(job); /* and looks again in any case, since the lock was free meanwhile */
        } else {
            pthread_cond_wait(&job->wake, &job->lock);
            may_touch = true;
        }
    }
    pthread_cond_broadcast(&job->wake);
    pthread_mutex_unlock(&job->lock);
}

titellus_status tit_page_draw(const tit_page *page, tit_pool *pool) {
    page_job job = {.page = page, .guard = page->direct->context->guard};
    pthread_mutex_init(&job.lock, NULL);
    pthread_cond_init(&job.wake, NULL);
    const titellus_status status = open_job(&job, pool == NULL);
    if (status == TITELLUS_OK && pool != NULL) {
        (page->is_last ? tit_pool_run_last : tit_pool_run)(pool, tit_pool_threads(pool), help_with_page, &job);
    } else if (status == TITELLUS_OK) {
        help_with_page(&job, 0U, 0U);
    }
    close_job(&job);
    pthread_cond_destroy(&job.wake);
    pthread_mutex_destroy(&job.lock);
    return tit_guard_status(job.guard);
}
