#include "long.h"

#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "leaf.h"
#include "memory.h"
#include "scan.h"

enum {
    LONG_PIXELS = 1 << 26, /* from which on pictures go in slices; below, photographs and maps are faster at once */
    MOST_WIDTH = 1 << 22, /* with which all that a slice holds can be counted in 32 bits */
    SLICE_SHARE = 20, /* a slice takes one part in so many of the memory */
    SLICE_BYTES = 26, /* for each of its pixels, about */
    MOST_SLICE_PIXELS = 1 << 20,
    LEAST_ROWS = 256, /* of a slice */
    TAIL_ROWS = 96, /* the last ones of a slice, among which the next may begin wherever least changes */
    QUIET = 48, /* so few changes along two rows and between them are as good as none */
    ROWS_AT_ONCE = 128, /* that are asked for */
    MOST_SLICES = TIT_MAX_THREADS,
    SPARE_DESK = 4, /* threads, below which one slice more than there are of them keeps all busy */
    USUAL_LEAVES = 24, /* at most, unless they get too large: many readers copy all of the page for each */
    LEAF_SHARE = 3, /* what is gathered takes one part in so many, and a little more */
    WHOLE_BYTES = 48, /* for a pixel of a picture that is written at once, at most and about */
    SENT_BYTES = 1 << 18, /* that a sink gets at a time, about */
};

static const size_t usual_memory = (size_t)1 << 28U;
static const size_t most_memory = (size_t)1 << 31U; /* more would only make a page wait longer */

typedef enum desk_state {
    DESK_FREE = 0,
    DESK_FILLED, /* with the rows of a slice */
    DESK_IN_USE,
    DESK_DONE,
} desk_state;

/* Where a slice is worked on. */
typedef struct desk {
    desk_state state; /* guarded by the lock */
    uint8_t *pixels; /* when the rows come from a function */
    tit_view view; /* of the slice */
    uint32_t first;
    tit_slice slice;
} desk;

typedef struct long_job {
    const tit_long *page;
    tit_pool *pool;
    tit_leaf *leaf;
    desk desks[MOST_SLICES]; /* that slices take in turn */
    uint32_t desk_count;
    uint32_t slice_rows;
    size_t stride; /* of rows that come from a function */
    uint8_t *rest; /* rows behind the end of a slice, for the next */
    uint32_t rest_rows;
    uint32_t most_rest;
    uint64_t *maps; /* for the search for that end */
    bool has_begun; /* the file */
    pthread_mutex_t lock; /* guards what follows */
    pthread_cond_t wake;
    uint32_t next_row; /* the first of the next slice to be filled */
    uint32_t next_fill; /* slices count from 0 on */
    uint32_t next_read;
    uint32_t next_take;
    bool is_filling;
    bool is_taking;
    bool is_full; /* the leaf */
    titellus_status status;
} long_job;

bool tit_is_long(uint32_t width, uint32_t height, const titellus_options *options) {
    const uint64_t pixels = (uint64_t)width * height;
    const size_t memory = (options != NULL) ? options->memory : 0U;
    return width <= MOST_WIDTH && (pixels > LONG_PIXELS || (memory != 0U && pixels > memory / WHOLE_BYTES));
}

static bool (*cancel_of(const tit_long *page))(void *context) {
    return (page->options != NULL) ? page->options->cancelled : NULL;
}

static void *cancel_context_of(const tit_long *page) {
    return (page->options != NULL) ? page->options->cancel_context : NULL;
}

/* Gets rows from the caller, whose function may use this library for its own ends. */
static titellus_status fetch(const tit_long *page, uint32_t first, uint32_t rows, uint8_t *to, size_t stride) {
    const titellus_rows *from = page->rows;
    for (uint32_t y = 0; y < rows; y += ROWS_AT_ONCE) {
        if (cancel_of(page) != NULL && tit_ask_caller(cancel_of(page), cancel_context_of(page))) {
            return TITELLUS_CANCELLED;
        }
        const uint32_t count = (rows - y < ROWS_AT_ONCE) ? rows - y : ROWS_AT_ONCE;
        tit_heap_worker *former = tit_heap_enter(NULL, 0U);
        const bool ok = from->read(from->context, first + y, count, to + y * stride, stride);
        tit_heap_leave(former);
        if (!ok) {
            return TITELLUS_SOURCE_FAILED;
        }
    }
    return TITELLUS_OK;
}

static uint32_t count_bits(const uint64_t *words, size_t count) {
    uint32_t bits = 0;
    for (size_t i = 0; i < count; ++i) {
        bits += (uint32_t)__builtin_popcountll(words[i]);
    }
    return bits;
}

/*
 * The row that the next slice is best begun with: near the end, where least changes, such as between two lines of text,
 * or farther back, such as above a photograph, when no row near the end will do.
 */
static uint32_t find_end(const long_job *job, const tit_view *v) {
    const size_t words = tit_row_words(v->width);
    const uint32_t all = (uint32_t)words * 64U;
    uint64_t *like_left = job->maps;
    uint64_t *like_up = job->maps + words;
    uint32_t best = v->height;
    uint32_t least = UINT32_MAX;
    uint32_t below = 0; /* what changes in the row below, and between it and this one */
    for (uint32_t back = 1; back <= job->most_rest && least > ((back > TAIL_ROWS) ? QUIET : 0U); ++back) {
        const uint32_t y = v->height - back;
        tit_scan_row(v, y, NULL, like_left, like_up);
        const uint32_t here = all - count_bits(like_left, words);
        const bool is_better = back <= TAIL_ROWS || here + below <= QUIET;
        if (back > 1U && is_better && here + below < least) {
            least = here + below;
            best = y + 1U;
        }
        below = here + (all - count_bits(like_up, words));
    }
    return best;
}

/* Fills a desk with the next rows, and decides where they end. */
static titellus_status fill(long_job *job, desk *d, uint32_t first, uint32_t *rows) {
    const tit_long *page = job->page;
    const uint32_t left = page->view.height - first;
    const uint32_t most = (left < job->slice_rows) ? left : job->slice_rows;
    d->first = first;
    d->view = page->view;
    d->view.height = most;
    if (page->rows == NULL) {
        d->view.pixels = page->view.pixels + first * page->view.stride;
    } else {
        d->view.pixels = d->pixels;
        d->view.stride = job->stride;
        memcpy(d->pixels, job->rest, job->rest_rows * job->stride);
        const titellus_status status = fetch(page, first + job->rest_rows, most - job->rest_rows,
                                             d->pixels + job->rest_rows * job->stride, job->stride);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    *rows = (most == left) ? most : find_end(job, &d->view);
    job->rest_rows = most - *rows;
    if (page->rows != NULL) {
        memcpy(job->rest, d->pixels + *rows * job->stride, job->rest_rows * job->stride);
    }
    d->view.height = *rows;
    return TITELLUS_OK;
}

static titellus_status status_of(const long_job *job, const tit_pool *pool) {
    return (tit_pool_is_stopped(pool) || tit_pool_is_stopped(job->pool)) ? TITELLUS_CANCELLED : TITELLUS_NO_MEMORY;
}

/* The first reason counts. */
static void fail(long_job *job, titellus_status status) {
    job->status = (job->status == TITELLUS_OK) ? status : job->status;
}

/* These are called with the lock held, and let go of it while they work. */
static void do_fill(long_job *job, desk *d) {
    const uint32_t first = job->next_row;
    uint32_t rows = 0;
    job->is_filling = true;
    pthread_mutex_unlock(&job->lock);
    const titellus_status status = fill(job, d, first, &rows);
    pthread_mutex_lock(&job->lock);
    job->is_filling = false;
    if (status != TITELLUS_OK) {
        fail(job, status);
        return;
    }
    d->state = DESK_FILLED;
    job->next_row += rows;
    job->next_fill += 1U;
}

static void do_read(long_job *job, desk *d) {
    job->next_read += 1U;
    d->state = DESK_IN_USE;
    pthread_mutex_unlock(&job->lock);
    const bool ok = tit_read_slice(&d->slice, &d->view, d->first, job->page->has_alpha);
    pthread_mutex_lock(&job->lock);
    d->state = DESK_DONE;
    if (!ok) {
        fail(job, status_of(job, d->slice.pool));
    }
}

static void do_take(long_job *job, desk *d) {
    job->is_taking = true;
    pthread_mutex_unlock(&job->lock);
    const tit_leaf_result result = tit_leaf_add(job->leaf, &d->slice);
    pthread_mutex_lock(&job->lock);
    job->is_taking = false;
    if (result == TIT_LEAF_FAILED || result == TIT_LEAF_STOPPED) {
        fail(job, (result == TIT_LEAF_STOPPED) ? TITELLUS_CANCELLED : TITELLUS_NO_MEMORY);
    } else if (result == TIT_LEAF_IS_FULL) {
        job->is_full = true;
    } else {
        d->state = DESK_FREE;
        job->next_take += 1U;
    }
}

/*
 * Each thread does what comes next until the leaf is full or has all slices. Rows are asked for early, as only one
 * thread at a time can do that, and so are slices taken.
 */
static void help(void *context, uint32_t worker, uint32_t index) {
    long_job *job = context;
    (void)worker;
    (void)index;
    pthread_mutex_lock(&job->lock);
    while (job->status == TITELLUS_OK && !job->is_full) {
        const bool all_filled = job->next_row == job->page->view.height;
        desk *to_take = &job->desks[job->next_take % job->desk_count];
        desk *to_fill = &job->desks[job->next_fill % job->desk_count];
        desk *to_read = &job->desks[job->next_read % job->desk_count];
        if (all_filled && job->next_take == job->next_fill && !job->is_filling) {
            break;
        }
        if (!job->is_taking && to_take->state == DESK_DONE) {
            do_take(job, to_take);
        } else if (!job->is_filling && !all_filled && to_fill->state == DESK_FREE) {
            do_fill(job, to_fill);
        } else if (to_read->state == DESK_FILLED) {
            do_read(job, to_read);
        } else {
            pthread_cond_wait(&job->wake, &job->lock);
            continue;
        }
        pthread_cond_broadcast(&job->wake);
    }
    pthread_cond_broadcast(&job->wake);
    pthread_mutex_unlock(&job->lock);
}

static bool send(const tit_long *page, const uint8_t *data, size_t size) {
    tit_heap_worker *former = tit_heap_enter(NULL, 0U);
    const bool ok = size == 0U || page->sink->write(page->sink->context, data, size);
    tit_heap_leave(former);
    return ok;
}

/* Hands parts to the sink, small ones together. */
static titellus_status send_file(const long_job *job, const tit_file *file) {
    uint8_t *buffer = tit_new(SENT_BYTES);
    if (buffer == NULL) {
        return status_of(job, job->pool);
    }
    size_t held = 0;
    bool ok = true;
    for (uint32_t i = 0; ok && i < file->count; ++i) {
        const tit_section *part = &file->parts[i];
        if (held + part->size > SENT_BYTES) {
            ok = send(job->page, buffer, held);
            held = 0;
        }
        if (part->size > SENT_BYTES) {
            ok = ok && send(job->page, part->data, part->size);
        } else {
            memcpy(buffer + held, part->data, part->size);
            held += part->size;
        }
    }
    ok = ok && send(job->page, buffer, held);
    tit_drop(buffer);
    return ok ? TITELLUS_OK : TITELLUS_SINK_FAILED;
}

/*
 * Writes the frames of the leaf, and before the first ones the header. As long as there is more to come it has to allow
 * for all that may follow.
 */
static titellus_status write_leaf(long_job *job, bool is_last) {
    const tit_view *v = &job->page->view;
    const bool is_only = is_last && !job->has_begun;
    const tit_leaf_place place = {
        .is_part = !is_only,
        .goes_on = !is_last,
        .has_alpha = is_only ? tit_leaf_is_clear(job->leaf) : job->page->has_alpha,
    };
    tit_file frames = {0};
    tit_file file = {0};
    tit_bits front = {0};
    if (!tit_code_leaf(job->leaf, job->pool, &place, &frames)) {
        return status_of(job, job->pool);
    }
    if (!job->has_begun) {
        frames.is_wide = frames.is_wide || !is_only;
        tit_format format = *v->format;
        format.has_alpha = place.has_alpha;
        if (!tit_put_file_header(&front, job->pool, v->width, v->height, &format, &frames) ||
            !tit_add_bits(&file, &front)) {
            return status_of(job, job->pool);
        }
    }
    job->has_begun = true;
    if (!tit_add_parts(&file, frames.parts, frames.count)) {
        return status_of(job, job->pool);
    }
    return tit_pool_is_stopped(job->pool) ? TITELLUS_CANCELLED : send_file(job, &file);
}

static titellus_status run(long_job *job) {
    for (bool is_last = false; !is_last;) {
        job->is_full = false;
        tit_pool_run(job->pool, tit_pool_threads(job->pool), help, job);
        if (job->status != TITELLUS_OK) {
            return job->status;
        }
        is_last = !job->is_full;
        for (uint32_t i = 0; is_last && i < job->desk_count; ++i) { /* they are of no more use */
            tit_close_slice(&job->desks[i].slice);
            free(job->desks[i].pixels);
            job->desks[i] = (desk){0};
        }
        const titellus_status status = write_leaf(job, is_last);
        if (status != TITELLUS_OK) {
            return status;
        }
        tit_pool_reset(job->pool);
        if (!is_last && !tit_empty_leaf(job->leaf)) {
            return TITELLUS_NO_MEMORY;
        }
    }
    return TITELLUS_OK;
}

static bool open_job(long_job *job) {
    const tit_long *page = job->page;
    const uint32_t width = page->view.width;
    const bool is_limited = page->options != NULL && page->options->memory != 0U;
    const uint32_t least_rows = is_limited ? 0U : page->view.height / USUAL_LEAVES + 1U;
    size_t memory = is_limited ? page->options->memory : usual_memory;
    memory = (memory < most_memory) ? memory : most_memory;
    const size_t share = memory / SLICE_SHARE / SLICE_BYTES;
    const uint32_t rows = ((share < MOST_SLICE_PIXELS) ? (uint32_t)share : (uint32_t)MOST_SLICE_PIXELS) / width;
    job->slice_rows = (rows < LEAST_ROWS) ? LEAST_ROWS : rows;
    job->stride = (size_t)width * page->view.bytes;
    job->pool = tit_pool_open(page->threads, page->threads, NULL);
    job->leaf = tit_open_leaf(memory / LEAF_SHARE, least_rows, cancel_of(page), cancel_context_of(page));
    job->maps = malloc(2U * tit_row_words(width) * sizeof *job->maps);
    job->most_rest = job->slice_rows / 2U;
    job->rest = malloc(job->most_rest * job->stride);
    if (job->pool == NULL || job->leaf == NULL || job->maps == NULL || job->rest == NULL) {
        return false;
    }
    tit_pool_watch(job->pool, cancel_of(page), cancel_context_of(page));
    const uint32_t threads = tit_pool_threads(job->pool);
    job->desk_count = (threads == 1U) ? 1U : (threads < SPARE_DESK) ? threads + 1U : threads;
    for (uint32_t i = 0; i < job->desk_count; ++i) {
        desk *d = &job->desks[i];
        d->pixels = (page->rows != NULL) ? malloc(job->slice_rows * job->stride) : NULL;
        if ((page->rows != NULL && d->pixels == NULL) ||
            !tit_open_slice(&d->slice, cancel_of(page), cancel_context_of(page))) {
            return false;
        }
    }
    return true;
}

static void close_job(long_job *job) {
    for (uint32_t i = 0; i < job->desk_count; ++i) {
        tit_close_slice(&job->desks[i].slice);
        free(job->desks[i].pixels);
    }
    tit_close_leaf(job->leaf);
    tit_pool_close(job->pool);
    free(job->maps);
    free(job->rest);
}

titellus_status tit_write_long(const tit_long *page) {
    long_job *job = calloc(1, sizeof *job);
    if (job == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    job->page = page;
    pthread_mutex_init(&job->lock, NULL);
    pthread_cond_init(&job->wake, NULL);
    const titellus_status status = open_job(job) ? run(job) : TITELLUS_NO_MEMORY;
    close_job(job);
    pthread_cond_destroy(&job->wake);
    pthread_mutex_destroy(&job->lock);
    free(job);
    return status;
}
