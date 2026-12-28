#include "whole.h"

#include <stdatomic.h>

#include "drawing.h"
#include "memory.h"
#include "photo.h"

typedef struct whole {
    const tit_view *view;
    tit_pool *pool;
    bool has_alpha;
    tit_file as_drawing;
    tit_file as_photo;
    bool drawing_fits;
    _Atomic bool failed;
} whole;

enum {
    ROWS_AT_ONCE = 64,
    UNHURRIED_PIXELS = 1 << 20, /* of a picture that is not opaque; larger ones are most often drawings */
};

typedef struct search {
    const tit_view *view;
    _Atomic bool found; /* a pixel that is not opaque */
} search;

static void search_rows(void *context, uint32_t worker, uint32_t index) {
    search *s = context;
    const tit_view *v = s->view;
    (void)worker;
    const uint32_t end = (v->height - index * ROWS_AT_ONCE < ROWS_AT_ONCE) ? v->height : (index + 1U) * ROWS_AT_ONCE;
    for (uint32_t y = index * ROWS_AT_ONCE; y < end && !atomic_load(&s->found); ++y) {
        const uint8_t *row = v->pixels + y * v->stride;
        uint32_t all = 255U;
        for (uint32_t x = 0; x < v->width; ++x) {
            all &= row[(size_t)x * 4U + 3U];
        }
        if (all != 255U) {
            atomic_store(&s->found, true);
        }
    }
}

bool tit_is_opaque(tit_pool *pool, const tit_view *view) {
    search s = {.view = view};
    tit_pool_run(pool, (view->height + ROWS_AT_ONCE - 1U) / ROWS_AT_ONCE, search_rows, &s);
    return !atomic_load(&s.found);
}

static bool add_photo(whole *w, bool has_time) {
    const tit_view *v = w->view;
    const tit_pixels pixels = {
        .view = v,
        .width = v->width,
        .height = v->height,
        .has_alpha = w->has_alpha,
        .has_time = has_time,
    };
    tit_photo photo = {0};
    const uint32_t group_dim = tit_photo_group_dim(&pixels);
    if (!tit_photo_code(&photo, w->pool, &pixels, group_dim)) {
        return false;
    }
    const tit_frame frame = {
        .kind = TIT_FRAME_PICTURE,
        .width = v->width,
        .height = v->height,
        .group_dim = group_dim,
        .has_alpha = w->has_alpha,
        .shared = photo.shared,
        .groups = photo.groups,
    };
    return tit_add_frame(&w->as_photo, &frame);
}

static bool add_drawing(whole *w) {
    const tit_drawing drawing = {
        .frame = {.kind = TIT_FRAME_PICTURE,
                  .width = w->view->width,
                  .height = w->view->height,
                  .group_dim = tit_drawing_group_dim(w->view->width, w->view->height),
                  .has_alpha = w->has_alpha},
        .view = w->view,
    };
    return tit_add_drawing(&w->as_drawing, w->pool, &drawing, &w->drawing_fits);
}

static void do_job(void *context, uint32_t worker, uint32_t index) {
    whole *w = context;
    (void)worker;
    const uint64_t area = (uint64_t)w->view->width * w->view->height;
    if (!((index == 0U) ? add_drawing(w) : add_photo(w, !w->has_alpha || area <= UNHURRIED_PIXELS))) {
        atomic_store(&w->failed, true);
    }
}

/* A way to write the picture, with the header that its file needs. */
typedef struct candidate {
    const tit_file *frames;
    tit_bits header;
    size_t size;
} candidate;

static bool finish(candidate *c, const whole *w, const tit_file *frames) {
    *c = (candidate){.frames = frames};
    if (!tit_put_file_header(&c->header, w->view->width, w->view->height, w->has_alpha, frames)) {
        return false;
    }
    c->size = c->header.len;
    for (uint32_t i = 0; i < frames->count; ++i) {
        c->size += frames->parts[i].size;
    }
    return true;
}

/*
 * Where the sample leaves it open what suits a picture best, both ways are tried side by side. As a drawing takes a
 * while, there is time for the slower way with photographs too, but for large pictures that are not opaque.
 */
bool tit_add_whole(tit_file *file, tit_pool *pool, const tit_view *view, const tit_region *all, bool has_alpha) {
    whole w = {.view = view, .pool = pool, .has_alpha = has_alpha};
    bool ok = true;
    const float open_from = 0.8F;
    const float open_to = has_alpha ? 2.0F : 1.2F; /* what is clear often repeats, which the sample does not see */
    if (all->map_cost > open_to) {
        ok = add_photo(&w, false);
    } else if (all->map_cost < open_from) {
        ok = add_drawing(&w) && (w.drawing_fits || add_photo(&w, false));
    } else {
        tit_pool_run(pool, 2U, do_job, &w);
        ok = !atomic_load(&w.failed);
    }
    candidate drawing;
    candidate photo;
    if (!ok || !finish(&drawing, &w, &w.as_drawing) || !finish(&photo, &w, &w.as_photo)) {
        return false;
    }
    const bool draw = w.drawing_fits && (w.as_photo.count == 0U || drawing.size < photo.size);
    const candidate *best = draw ? &drawing : &photo;
    return tit_add_bits(file, &best->header) && tit_add_parts(file, best->frames->parts, best->frames->count);
}
