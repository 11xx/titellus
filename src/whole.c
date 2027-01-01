#include "whole.h"

#include <stdatomic.h>

#include "drawing.h"
#include "folded.h"
#include "memory.h"
#include "photo.h"
#include "photo_deep.h"

typedef struct whole {
    const tit_view *view;
    tit_pool *pool;
    bool has_alpha;
    tit_file as_drawing;
    tit_file as_photo;
    bool drawing_fits;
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

static tit_frame frame_of(const whole *w) {
    return (tit_frame){
        .kind = TIT_FRAME_PICTURE,
        .width = w->view->width,
        .height = w->view->height,
        .has_alpha = w->has_alpha,
        .is_grey = w->view->format->is_grey,
    };
}

static bool add_photo(whole *w, tit_photo_pace pace) {
    const tit_view *v = w->view;
    if (v->deep != NULL) {
        return tit_add_deep_photo(&w->as_photo, w->pool, &(tit_deep_photo){.frame = frame_of(w), .deep = v->deep});
    }
    const tit_pixels pixels = {
        .view = v,
        .width = v->width,
        .height = v->height,
        .has_alpha = w->has_alpha,
        .pace = pace,
    };
    tit_photo photo = {0};
    const uint32_t group_dim = tit_photo_group_dim(&pixels);
    if (!tit_photo_code(&photo, w->pool, &pixels, group_dim)) {
        return false;
    }
    tit_frame frame = frame_of(w);
    frame.group_dim = group_dim;
    frame.shared = photo.shared;
    frame.groups = photo.groups;
    return tit_add_frame(&w->as_photo, &frame);
}

/* limit is the size of the other way, or 0. */
static bool add_drawing(whole *w, size_t limit) {
    tit_drawing drawing = {.frame = frame_of(w), .view = w->view, .limit = limit};
    drawing.frame.group_dim = tit_drawing_group_dim(w->view->width, w->view->height);
    return tit_add_drawing(&w->as_drawing, w->pool, &drawing, &w->drawing_fits);
}

/* A way to write the picture, with the header that its file needs. */
typedef struct candidate {
    const tit_file *frames;
    tit_bits header;
    size_t size;
} candidate;

static bool finish(candidate *c, const whole *w, const tit_file *frames) {
    *c = (candidate){.frames = frames};
    tit_format format = *w->view->format;
    format.has_alpha = w->has_alpha;
    if (!tit_put_file_header(&c->header, w->pool, w->view->width, w->view->height, &format, frames)) {
        return false;
    }
    c->size = c->header.len + tit_file_size(frames);
    return true;
}

static bool add_candidate(tit_file *file, const candidate *c) {
    return tit_add_bits(file, &c->header) && tit_add_parts(file, c->frames->parts, c->frames->count);
}

/*
 * Where the sample leaves it open what suits a picture best, both ways are tried. That is seldom so without alpha, and
 * a drawing is chosen in doubt, as it is read much faster. What is clear often repeats, which the sample does not see,
 * and a drawing takes a while, so there is time for the slower way with photographs too, but for large pictures.
 */
bool tit_add_whole(tit_file *file, tit_pool *pool, const tit_view *view, const tit_region *all, bool has_alpha,
                   tit_whole_way way) {
    whole w = {.view = view, .pool = pool, .has_alpha = has_alpha};
    const float open_from = has_alpha ? 0.8F : 1.05F;
    const float shaded_from = 1.2F;
    const float open_to = has_alpha ? 2.0F : shaded_from;
    const bool is_small = (uint64_t)view->width * view->height <= UNHURRIED_PIXELS;
    const tit_photo_pace pace = (way == TIT_WHOLE_HURRIED) ? TIT_PHOTO_HURRIED : TIT_PHOTO_USUAL;
    if (way == TIT_WHOLE_ICON && all->map_cost > shaded_from) {
        tit_file frames = {0};
        candidate folded;
        bool fits = false;
        if (!tit_add_folded(&frames, pool, view, is_small ? TIT_PHOTO_UNHURRIED : TIT_PHOTO_USUAL, &fits)) {
            return false;
        }
        if (fits) {
            return finish(&folded, &w, &frames) && add_candidate(file, &folded);
        }
    }
    bool ok = true;
    if (way == TIT_WHOLE_BOTH || (all->map_cost >= open_from && all->map_cost <= open_to)) {
        ok = add_photo(&w, (has_alpha && is_small) ? TIT_PHOTO_UNHURRIED : pace) &&
             add_drawing(&w, tit_file_size(&w.as_photo));
    } else if (all->map_cost > open_to) {
        ok = add_photo(&w, pace);
    } else {
        ok = add_drawing(&w, 0U) && (w.drawing_fits || add_photo(&w, pace));
    }
    candidate drawing;
    candidate photo;
    if (!ok || !finish(&drawing, &w, &w.as_drawing) || !finish(&photo, &w, &w.as_photo)) {
        return false;
    }
    const bool draw = w.drawing_fits && (w.as_photo.count == 0U || drawing.size < photo.size);
    return add_candidate(file, draw ? &drawing : &photo);
}
