#include "read_draw.h"

#include <stdlib.h>

#include "read_direct.h"
#include "read_page.h"
#include "read_sheet.h"
#include "read_slopes.h"
#include "read_turns.h"
#include "relay.h"

enum {
    PIXELS_PER_THREAD = 1 << 15, /* on the general way */
    PHOTO_ROWS = 32, /* of one channel that are read before the thread looks around */
};

/* What the kinds of groups cost, in nanoseconds for a hundred samples or bytes, and what a thread has to save. */
enum {
    COST_LANES = 5600, /* for a sample of all lanes */
    COST_SLOPE_LANES = 2000, /* the same, of any depth */
    COST_MOST_LANES = 7300, /* of twice as many */
    COST_LEVEL_LANES = 2200,
    COST_PAIR_LANES = 7000,
    COST_SET_LANES = 7600,
    COST_NUMBER_LANES = 4100,
    COST_MOST_NUMBER_LANES = 6900,
    COST_NUMBERS = 1900,
    COST_BY_SETS = 2500,
    COST_SAMPLES = 4000,
    COST_PIXELS = 70, /* of the last frame, with what lies on it */
    COST_BYTES = 5000,
    COST_COLOURS = 10000, /* of a palette */
    COST_GROUND_PIXELS = 2, /* of its ground alone */
    COST_GROUND_BYTES = 25000,
    COST_THREAD = 700000,
};

/* What a part of the picture needs of one frame. */
typedef struct need {
    bool used;
    tit_area area; /* of the picture after the frame; of the frame itself when it keeps itself */
    uint8_t *groups; /* of a frame that keeps itself: which ones are to be drawn */
    uint32_t *list; /* the groups to be drawn, in their order */
    uint32_t count;
} need;

/* The work of drawing one frame, shared by all threads. */
typedef struct frame_job {
    const tit_drawing *drawing;
    tit_read_frame *frame;
    const need *need;
    const tit_output *output; /* for a frame that is shown as it is, or null */
} frame_job;

static const tit_frame_context *context_of(const frame_job *job) {
    return &job->drawing->context;
}

static tit_area whole_frame(const tit_frame_header *f) {
    return (tit_area){.width = f->width, .height = f->height};
}

/* Moves an area of the picture to where it lies on a frame, and cuts off what is not on it. */
static tit_area area_on_frame(const tit_frame_header *f, tit_area a) {
    int64_t left = (int64_t)a.left - f->left;
    int64_t top = (int64_t)a.top - f->top;
    int64_t right = left + a.width;
    int64_t bottom = top + a.height;
    left = (left < 0) ? 0 : left;
    top = (top < 0) ? 0 : top;
    right = (right > (int64_t)f->width) ? (int64_t)f->width : right;
    bottom = (bottom > (int64_t)f->height) ? (int64_t)f->height : bottom;
    if (right <= left || bottom <= top) {
        return (tit_area){0};
    }
    return (tit_area){(uint32_t)left, (uint32_t)top, (uint32_t)(right - left), (uint32_t)(bottom - top)};
}

static tit_area area_on_picture(const tit_frame_header *f, tit_area a) {
    a.left = (uint32_t)((int64_t)a.left + f->left);
    a.top = (uint32_t)((int64_t)a.top + f->top);
    return a;
}

/* The smallest area that holds both. */
static tit_area join_areas(tit_area a, tit_area b) {
    if (tit_area_is_empty(a) || tit_area_is_empty(b)) {
        return tit_area_is_empty(a) ? b : a;
    }
    const uint32_t left = (a.left < b.left) ? a.left : b.left;
    const uint32_t top = (a.top < b.top) ? a.top : b.top;
    const uint32_t right = (a.left + a.width > b.left + b.width) ? a.left + a.width : b.left + b.width;
    const uint32_t bottom = (a.top + a.height > b.top + b.height) ? a.top + a.height : b.top + b.height;
    return (tit_area){.left = left, .top = top, .width = right - left, .height = bottom - top};
}

static bool contains(tit_area outer, tit_area inner) {
    return !tit_area_is_empty(outer) && outer.left <= inner.left && outer.top <= inner.top &&
           outer.left + outer.width >= inner.left + inner.width && outer.top + outer.height >= inner.top + inner.height;
}

static uint8_t blend_mode(const tit_frame_header *f, const tit_plane_kinds *k, uint32_t plane) {
    if (f->blends == NULL) {
        return TIT_BLEND_REPLACE;
    }
    return f->blends[(plane < k->colours) ? 0U : plane - k->colours + 1U].mode;
}

/* Whether the old samples of a plane are the alpha by which others are weighted, although it may be replaced itself. */
static bool weighs_others(const tit_frame_header *f, const tit_plane_kinds *k, uint32_t plane) {
    for (uint32_t i = 0; i <= k->extras && plane >= k->colours; ++i) {
        if (f->blends[i].mode == TIT_BLEND_OVER && f->blends[i].alpha == plane - k->colours) {
            return true;
        }
    }
    return false;
}

/* The frame below that a plane is blended with, if any of it matters. */
static int32_t blend_source(const tit_read_frame *frame, const tit_plane_kinds *k, uint32_t plane) {
    const tit_frame_header *f = &frame->header;
    if (f->blends == NULL ||
        (f->covers && blend_mode(f, k, plane) == TIT_BLEND_REPLACE && !weighs_others(f, k, plane))) {
        return TIT_NO_FRAME;
    }
    return frame->slots[f->blends[(plane < k->colours) ? 0U : plane - k->colours + 1U].source];
}

/* Whether nothing of what lies below a frame can be seen, or matters to it. */
static bool hides_all(const tit_frame_header *f, const tit_plane_kinds *k) {
    bool hides = f->covers;
    for (uint32_t i = 0; i < tit_plane_count(k); ++i) {
        hides = hides && blend_mode(f, k, i) == TIT_BLEND_REPLACE;
    }
    return hides;
}

/* The part of a group that has to be drawn, on the frame. */
static tit_area group_part(const tit_read_frame *frame, const need *n, uint32_t group) {
    const tit_area a = tit_area_of_group(&frame->header, group);
    return frame->header.keeps_itself ? a : tit_area_meet(a, area_on_frame(&frame->header, n->area));
}

static tit_area patch_area(const tit_patches *p, const tit_patch *patch) {
    const tit_patch_source *s = &p->sources[patch->source];
    return (tit_area){.left = patch->left, .top = patch->top, .width = s->width, .height = s->height};
}

static titellus_status want_groups(const tit_drawing *d, need *needs, int32_t index, tit_area area) {
    const tit_read_frame *frame = &d->frames[index];
    const tit_frame_header *f = &frame->header;
    need *n = &needs[index];
    if (n->groups == NULL) {
        n->groups = tit_guard_calloc(d->context.guard, tit_frame_groups(f), 1U);
        if (n->groups == NULL) {
            return tit_guard_status(d->context.guard);
        }
    }
    n->used = true;
    for (uint32_t y = area.top / f->group_dim; y <= (area.top + area.height - 1U) / f->group_dim; ++y) {
        for (uint32_t x = area.left / f->group_dim; x <= (area.left + area.width - 1U) / f->group_dim; ++x) {
            n->groups[y * f->columns + x] = 1U;
        }
    }
    return TITELLUS_OK;
}

/* Asks for the sources of all patches that touch what is drawn of a group. asked notes those that are wanted whole. */
static titellus_status want_patch_sources(const tit_drawing *d, need *needs, const tit_read_frame *frame,
                                          uint32_t group, tit_area part, uint8_t *asked) {
    const tit_patches *p = &frame->patches;
    if (!tit_guard_spend(d->context.guard, p->first[group + 1U] - p->first[group])) {
        return tit_guard_status(d->context.guard);
    }
    for (uint32_t i = p->first[group]; i < p->first[group + 1U]; ++i) {
        const tit_patch *patch = &p->items[p->touching[i]];
        const tit_patch_source *s = &p->sources[patch->source];
        if (asked[patch->source] != 0U) {
            continue;
        }
        tit_area a = tit_area_meet(part, patch_area(p, patch));
        if (tit_area_is_empty(a)) {
            continue;
        }
        asked[patch->source] = (a.width == s->width && a.height == s->height) ? 1U : 0U;
        a.left += s->left - patch->left;
        a.top += s->top - patch->top;
        const titellus_status status = want_groups(d, needs, frame->slots[s->slot], a);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

static titellus_status open_frame(const tit_drawing *d, bool may_be_late, tit_read_frame *frame) {
    const tit_frame_header *slots[TIT_SLOTS] = {NULL};
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        slots[i] = (frame->slots[i] == TIT_NO_FRAME) ? NULL : &d->frames[frame->slots[i]].header;
    }
    return tit_frame_open(&d->context, slots, may_be_late, frame);
}

/* Lists the groups of a frame that are to be drawn, and asks earlier frames for what they need. */
static titellus_status plan_frame(const tit_drawing *d, need *needs, uint32_t index) {
    tit_read_frame *frame = &d->frames[index];
    const tit_frame_header *f = &frame->header;
    need *n = &needs[index];
    const tit_plane_kinds *k = &d->context.kinds;
    titellus_status status = frame->opened ? TITELLUS_OK : open_frame(d, false, frame);
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t groups = tit_frame_groups(f);
    n->list = tit_guard_alloc(d->context.guard, groups, sizeof *n->list);
    uint8_t *asked = tit_guard_calloc(d->context.guard, (size_t)frame->patches.source_count + 1U, 1U);
    if (n->list == NULL || asked == NULL) {
        tit_guard_free(d->context.guard, asked);
        return tit_guard_status(d->context.guard);
    }
    for (uint32_t g = 0; g < groups && status == TITELLUS_OK; ++g) {
        const bool wanted = !f->keeps_itself || (n->groups[g] != 0U && (frame->has == NULL || frame->has[g] == 0U));
        const tit_area part = wanted ? group_part(frame, n, g) : (tit_area){0};
        if (tit_area_is_empty(part)) {
            continue;
        }
        n->list[n->count++] = g;
        if (frame->patches.count > 0U) {
            status = want_patch_sources(d, needs, frame, g, part, asked);
        }
    }
    tit_guard_free(d->context.guard, asked);
    for (uint32_t i = 0; i < tit_plane_count(k) && !f->keeps_itself && status == TITELLUS_OK; ++i) {
        const int32_t source = blend_source(frame, k, i);
        if (source == TIT_NO_FRAME) {
            continue;
        }
        if (d->frames[source].header.keeps_itself) {
            return TITELLUS_DAMAGED; /* kept from before the step that frames are blended after */
        }
        needs[source].used = true;
        needs[source].area = join_areas(needs[source].area, n->area);
    }
    return status;
}

static titellus_status plan(const tit_drawing *d, tit_area area, need *needs) {
    needs[d->count - 1U] = (need){.used = true, .area = area};
    for (uint32_t i = d->count; i-- > 0U;) {
        need *n = &needs[i];
        const tit_read_frame *frame = &d->frames[i];
        if (n->used && !frame->header.keeps_itself && frame->kept != NULL && contains(frame->kept_area, n->area)) {
            n->used = false;
        }
        if (n->used) {
            const titellus_status status = plan_frame(d, needs, i);
            if (status != TITELLUS_OK) {
                return status;
            }
        }
    }
    return TITELLUS_OK;
}

/* Pointers to a row in each of the planes. */
static void point_at(const tit_plane *planes, uint32_t count, uint32_t left, uint32_t top, int32_t **rows) {
    for (uint32_t i = 0; i < count; ++i) {
        rows[i] = planes[i].data + (size_t)top * planes[i].stride + left;
    }
}

/* Blends an area of some planes onto others; both have it at a place of their own. */
static bool blend_area(const tit_plane_kinds *k, const tit_blend *blends, const tit_plane *from, uint32_t from_left,
                       uint32_t from_top, const tit_plane *onto, tit_area to) {
    int32_t *sources[TIT_PLANES];
    int32_t *targets[TIT_PLANES];
    for (uint32_t y = 0; y < to.height; ++y) {
        point_at(from, tit_plane_count(k), from_left, from_top + y, sources);
        point_at(onto, tit_plane_count(k), to.left, to.top + y, targets);
        if (!tit_blend_row(k, blends, (const int32_t *const *)sources, targets, to.width)) {
            return false;
        }
    }
    return true;
}

/* Puts the patches of a group on its samples, as far as they lie on part. */
static titellus_status put_patches(const frame_job *job, uint32_t group, tit_area part, const tit_modular *samples) {
    const tit_patches *p = &job->frame->patches;
    const tit_plane_kinds *k = &context_of(job)->kinds;
    const tit_area whole = tit_area_of_group(&job->frame->header, group);
    for (uint32_t i = p->first[group]; i < p->first[group + 1U]; ++i) {
        const tit_patch *patch = &p->items[p->touching[i]];
        const tit_patch_source *s = &p->sources[patch->source];
        tit_area a = tit_area_meet(part, patch_area(p, patch));
        if (tit_area_is_empty(a)) {
            continue;
        }
        if (!tit_guard_spend(context_of(job)->guard, (uint64_t)a.width * a.height * tit_plane_count(k))) {
            return tit_guard_status(context_of(job)->guard);
        }
        const uint32_t from_left = a.left - patch->left + s->left;
        const uint32_t from_top = a.top - patch->top + s->top;
        const tit_plane *from = job->drawing->frames[job->frame->slots[s->slot]].kept;
        a.left -= whole.left;
        a.top -= whole.top;
        if (!blend_area(k, p->blends + patch->blends, from, from_left, from_top, samples->planes, a)) {
            return TITELLUS_UNSUPPORTED;
        }
    }
    return TITELLUS_OK;
}

/* Gives borrowed samples memory of their own, so that they can be changed. */
static titellus_status copy_samples(tit_guard *guard, tit_modular *samples) {
    for (uint32_t i = 0; i < samples->count; ++i) {
        tit_plane *p = &samples->planes[i];
        const tit_plane from = *p;
        p->data = NULL;
        const titellus_status status = tit_plane_reserve(guard, p, false);
        if (status != TITELLUS_OK) {
            return status;
        }
        for (uint32_t y = 0; y < p->height; ++y) {
            memcpy(p->data + (size_t)y * p->stride, from.data + (size_t)y * from.stride, p->width * sizeof *p->data);
        }
    }
    return TITELLUS_OK;
}

/* Hands the finished samples of a group on to where they are wanted. */
static titellus_status deliver(const frame_job *job, uint32_t group, tit_area part, const tit_modular *samples) {
    const tit_frame_header *f = &job->frame->header;
    const tit_plane_kinds *k = &context_of(job)->kinds;
    const tit_area whole = tit_area_of_group(f, group);
    const uint32_t from_left = part.left - whole.left;
    const uint32_t from_top = part.top - whole.top;
    static const tit_blend replace[TIT_PLANES] = {{0}};
    if (job->output != NULL) {
        const uint32_t top = area_on_picture(f, part).top - job->output->area.top;
        tit_touch_rows(job->drawing->touch, top, top + part.height);
        tit_output_write(job->output, samples->planes, from_left, from_top, area_on_picture(f, part));
        return TITELLUS_OK;
    }
    tit_read_frame *frame = job->frame;
    if (f->keeps_itself && frame->complete) {
        return TITELLUS_OK; /* the samples are a view of what is kept */
    }
    tit_area to = f->keeps_itself ? part : area_on_picture(f, part);
    to.left -= frame->kept_area.left;
    to.top -= frame->kept_area.top;
    const tit_blend *blends = (f->keeps_itself || f->blends == NULL) ? replace : f->blends;
    return blend_area(k, blends, samples->planes, from_left, from_top, frame->kept, to) ? TITELLUS_OK
                                                                                        : TITELLUS_UNSUPPORTED;
}

static void draw_group(void *context, uint32_t worker, uint32_t index) {
    const frame_job *job = context;
    const tit_frame_context *c = context_of(job);
    (void)worker;
    if (tit_guard_status(c->guard) != TITELLUS_OK) {
        return;
    }
    const uint32_t group = job->need->list[index];
    const tit_area part = group_part(job->frame, job->need, group);
    tit_modular samples;
    titellus_status status = tit_frame_read_group(c, job->frame, group, &samples);
    if (status == TITELLUS_OK && job->frame->patches.count > 0U) {
        if (job->frame->complete && !job->frame->header.keeps_itself) {
            status = copy_samples(c->guard, &samples);
        }
        if (status == TITELLUS_OK) {
            status = put_patches(job, group, part, &samples);
        }
    }
    if (status == TITELLUS_OK) {
        status = deliver(job, group, part, &samples);
    }
    tit_modular_close(c->guard, &samples);
    if (status != TITELLUS_OK) {
        tit_guard_fail(c->guard, status);
    } else if (job->frame->has != NULL) {
        job->frame->has[group] = 1U;
    }
}

static void read_shared_group(void *context, uint32_t worker, uint32_t index) {
    const frame_job *job = context;
    const tit_frame_context *c = context_of(job);
    (void)worker;
    if (tit_guard_status(c->guard) == TITELLUS_OK) {
        const titellus_status status = tit_frame_read_shared(c, job->frame, index);
        if (status != TITELLUS_OK) {
            tit_guard_fail(c->guard, status);
        }
    }
}

void tit_drawing_open_heap(tit_drawing *d) {
    if (d->heap == NULL) {
        d->heap = tit_heap_open(d->threads, d->heap_size);
    }
}

static void stop_touching(tit_drawing *d) {
    if (d->is_touching) {
        tit_touch_stop(d->touch);
        tit_pool_end(d->pool, &d->touching);
        d->is_touching = false;
    }
}

/* Lets up to this many threads work from here on. */
static titellus_status start_threads(tit_drawing *d, const tit_output *output, uint32_t threads) {
    if (d->pool != NULL && tit_pool_is_over(d->pool)) {
        stop_touching(d);
        tit_pool_close(d->pool);
        d->pool = NULL;
    }
    if (d->pool != NULL) {
        tit_pool_want(d->pool, threads);
    } else if (!d->is_alone && threads > 1U) {
        tit_drawing_open_heap(d);
        d->pool = (d->heap != NULL) ? tit_pool_open(d->threads, threads, d->heap) : NULL;
        if (d->pool == NULL) {
            return TITELLUS_NO_MEMORY;
        }
    }
    if (d->pool != NULL && d->touch == NULL) {
        d->touch = tit_touch_open(d->context.guard, output->origin, output->step_y, output->area.height);
        if (d->touch == NULL) {
            return tit_guard_status(d->context.guard);
        }
    }
    return TITELLUS_OK;
}

void tit_drawing_stop_threads(tit_drawing *d) {
    tit_pool_close(d->pool);
    d->pool = NULL;
    d->is_alone = true;
}

static titellus_status run(const tit_drawing *d, uint32_t count, tit_task task, void *job) {
    if (d->pool != NULL) {
        tit_pool_run(d->pool, count, task, job);
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            task(job, 0U, i);
        }
    }
    return tit_guard_status(d->context.guard);
}

/* Frames that are opened side by side: the last one, and those that its patches may come from. */
typedef struct early_job {
    const tit_drawing *drawing;
    uint32_t frames[TIT_SLOTS + 1]; /* the one with the longest front first */
    uint8_t *rooms[TIT_SLOTS + 1]; /* for the ink of each, or null */
    uint32_t bytes; /* of a pixel of the output, or 0 when there is no short way to it */
    uint32_t count;
} early_job;

static uint32_t front_of(const early_job *job, uint32_t frame) {
    return job->drawing->frames[frame].header.sections[0].size;
}

static void add_early(early_job *job, int32_t frame) {
    if (frame == TIT_NO_FRAME || job->drawing->frames[frame].opened) {
        return;
    }
    for (uint32_t i = 0; i < job->count; ++i) {
        if (job->frames[i] == (uint32_t)frame) {
            return;
        }
    }
    uint32_t at = job->count++;
    for (; at > 0U && front_of(job, job->frames[at - 1U]) < front_of(job, (uint32_t)frame); --at) {
        job->frames[at] = job->frames[at - 1U];
    }
    job->frames[at] = (uint32_t)frame;
}

/*
 * Opens a frame, or for the second half of the numbers makes room for its samples. A frame that fails is left closed: if
 * it is needed, opening it again gives the reason.
 */
static void open_early(void *context, uint32_t worker, uint32_t index) {
    early_job *job = context;
    const tit_drawing *d = job->drawing;
    tit_read_frame *frame = &d->frames[job->frames[index % job->count]];
    (void)worker;
    if (index >= job->count) {
        const bool is_sheet = job->bytes > 0U && frame->header.keeps_itself;
        job->rooms[index - job->count] = is_sheet ? tit_sheet_room(&d->context, &frame->header, job->bytes) : NULL;
        return;
    }
    if (open_frame(d, true, frame) != TITELLUS_OK) {
        tit_frame_reset(d->context.guard, frame, tit_plane_count(&d->context.kinds));
    }
}

/* How many threads are worth it for the whole picture, as far as its headers tell. */
static uint32_t guess_threads(const tit_drawing *d, const tit_frame_header *f) {
    const uint64_t area = (uint64_t)f->width * f->height;
    uint64_t cost = area * COST_PIXELS + (uint64_t)d->context.size * COST_BYTES;
    uint64_t most = d->threads;
    if (!f->has_patches) { /* most likely a photograph, of which each thread takes many groups at once */
        const uint64_t samples = area * tit_plane_count(&d->context.kinds) * (COST_LANES / TIT_LANES);
        const uint64_t batches = tit_divide_up(tit_frame_groups(f), TIT_LANES);
        cost = (samples < cost) ? samples : cost;
        most = (batches < most) ? batches : most;
    }
    const uint64_t threads = 1U + cost / 100U / COST_THREAD;
    return (uint32_t)((threads < most) ? threads : most);
}

static void touch_pages(void *context, uint32_t worker, uint32_t index) {
    const tit_drawing *d = context;
    (void)worker;
    (void)index;
    while (tit_guard_status(d->context.guard) == TITELLUS_OK && tit_touch_next(d->touch)) {
    }
}

/*
 * When all of a picture is drawn, its sheets are most likely needed, and several threads can open them side by side.
 * Meanwhile one touches the memory of the output.
 */
static titellus_status open_frames(tit_drawing *d, const tit_output *output) {
    const tit_read_frame *last = &d->frames[d->count - 1U];
    const tit_frame_header *f = &last->header;
    const uint32_t threads = guess_threads(d, f);
    if (d->is_tight || d->is_alone || threads <= 1U || !f->covers || output->area.width < f->width ||
        output->area.height < f->height) {
        return TITELLUS_OK;
    }
    const titellus_status status = start_threads(d, output, threads);
    if (status != TITELLUS_OK) {
        return status;
    }
    d->is_touching = true;
    tit_pool_begin(d->pool, &d->touching, 1U, touch_pages, d);
    early_job job = {.drawing = d,
                     .bytes = tit_layout_is_usual(output->layout) ? tit_layout_bytes(output->layout) : 0U};
    add_early(&job, (int32_t)d->count - 1);
    for (uint32_t i = 0; i < TIT_SLOTS && f->has_patches; ++i) {
        add_early(&job, last->slots[i]);
    }
    const titellus_status early = run(d, job.count * 2U, open_early, &job);
    for (uint32_t i = 0; i < job.count; ++i) {
        tit_read_frame *frame = &d->frames[job.frames[i]];
        if (frame->opened && frame->ink == NULL && job.rooms[i] != NULL) {
            frame->ink = job.rooms[i];
            frame->ink_bytes = job.bytes;
        } else {
            tit_guard_free(d->context.guard, job.rooms[i]);
        }
    }
    return early;
}

/* Makes room for what is kept of a frame. What a blended frame lies on is put there first. */
static titellus_status prepare_kept(const tit_drawing *d, tit_read_frame *frame, const need *n) {
    const tit_plane_kinds *k = &d->context.kinds;
    const uint32_t planes = tit_plane_count(k);
    tit_guard *guard = d->context.guard;
    const bool itself = frame->header.keeps_itself;
    if (itself && frame->kept != NULL) {
        return TITELLUS_OK;
    }
    tit_frame_forget(guard, frame, planes);
    frame->kept_area = itself ? whole_frame(&frame->header) : n->area;
    frame->kept = tit_guard_calloc(guard, planes, sizeof *frame->kept);
    frame->has = itself ? tit_guard_calloc(guard, tit_frame_groups(&frame->header), 1U) : NULL;
    if (frame->kept == NULL || (itself && frame->has == NULL)) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = 0; i < planes; ++i) {
        tit_plane *p = &frame->kept[i];
        if (itself && frame->complete) {
            *p = frame->shared.planes[i];
            p->borrowed = true;
            continue;
        }
        p->width = frame->kept_area.width;
        p->height = frame->kept_area.height;
        const titellus_status status = tit_plane_reserve(guard, p, true);
        if (status != TITELLUS_OK) {
            return status;
        }
        const int32_t source = itself ? TIT_NO_FRAME : blend_source(frame, k, i);
        if (source == TIT_NO_FRAME) {
            continue;
        }
        const tit_read_frame *below = &d->frames[source];
        const tit_plane *from = &below->kept[i];
        for (uint32_t y = 0; y < p->height; ++y) {
            const size_t row = (size_t)(frame->kept_area.top - below->kept_area.top) + y;
            memcpy(p->data + (size_t)y * p->stride,
                   from->data + row * from->stride + (frame->kept_area.left - below->kept_area.left),
                   p->width * sizeof *p->data);
        }
    }
    return TITELLUS_OK;
}

/* Reads the planes that all groups share, for frames whose groups cannot be finished one by one. */
static titellus_status complete_frame(const tit_drawing *d, tit_read_frame *frame) {
    if (frame->local || frame->complete) {
        return TITELLUS_OK;
    }
    const tit_frame_header *f = &frame->header;
    frame_job job = {.drawing = d, .frame = frame};
    titellus_status status = tit_frame_read_late(&d->context, frame);
    if (status == TITELLUS_OK && frame->here < frame->shared.count) {
        status = run(d, tit_frame_low_groups(f) + tit_frame_groups(f), read_shared_group, &job);
    }
    return (status == TITELLUS_OK) ? tit_frame_complete(&d->context, frame) : status;
}

static titellus_status draw_frame(const tit_drawing *d, uint32_t index, const need *needs, const tit_output *output) {
    const need *n = &needs[index];
    tit_read_frame *frame = &d->frames[index];
    const bool is_last = index + 1U == d->count;
    frame_job job = {.drawing = d, .frame = frame, .need = n};
    titellus_status status = complete_frame(d, frame);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (is_last && hides_all(&frame->header, &d->context.kinds)) {
        job.output = output;
        return run(d, n->count, draw_group, &job);
    }
    status = prepare_kept(d, frame, n);
    if (status == TITELLUS_OK) {
        status = run(d, n->count, draw_group, &job);
    }
    if (is_last) {
        if (status == TITELLUS_OK) {
            tit_touch_rows(d->touch, 0U, output->area.height);
            tit_output_write(output, frame->kept, 0U, 0U, n->area);
        }
        tit_frame_forget(d->context.guard, frame, tit_plane_count(&d->context.kinds));
    }
    return status;
}

/* Groups of one frame that are read together. */
typedef struct batch {
    uint32_t frame;
    uint32_t count;
    uint32_t groups[TIT_MOST_LANES];
    uint64_t cost; /* about, in nanoseconds */
    uint32_t set; /* its number in the turns of its frame, if that has some */
} batch;

typedef struct batch_state {
    _Atomic bool is_done;
    tit_lane_batch *photo; /* groups of a photograph that are read in parts, while they are */
} batch_state;

/* The groups of a frame that threads read in turns, each batch of them as a set. */
typedef struct frame_turns {
    struct direct_job *job;
    tit_turns *turns;
    tit_turns_set *sets;
    uint32_t *batches; /* for each set the number of its batch */
    uint32_t count;
    bool brings_colours; /* there is one batch, without turns, that has to read them first */
} frame_turns;

/* The work of drawing the short way. */
typedef struct direct_job {
    tit_drawing *drawing;
    const need *needs;
    tit_direct *direct;
    const tit_direct *below; /* what is added to each group, or null */
    int32_t base; /* the frame of that, or TIT_NO_FRAME */
    batch *batches;
    batch_state *states;
    frame_turns *turns; /* for each frame; those without a count are read batch by batch */
    tit_relay relay; /* of the batches */
    uint32_t **places; /* for each sheet and group the number of its batch, once they are sorted */
    tit_touch **sheets; /* for each frame the memory of its ink by rows, where that is new, or null */
    uint32_t count;
    uint32_t sheet_batches; /* the first ones, which are those of sheets */
    _Atomic bool failed; /* to fit the short way */
} direct_job;

/* Bytes of a group of the last frame. */
static uint64_t bytes_of_group(const tit_read_frame *frame, uint32_t group) {
    const tit_frame_header *f = &frame->header;
    return frame->local ? f->sections[2U + tit_frame_low_groups(f) + group].size : 0U;
}

/* What reading the ground of a group costs, without painting anything. */
static uint64_t cost_of_ground(const tit_read_frame *frame, uint32_t group) {
    const tit_area a = tit_area_of_group(&frame->header, group);
    const uint64_t area = (uint64_t)a.width * a.height;
    return (area * COST_GROUND_PIXELS + bytes_of_group(frame, group) * COST_GROUND_BYTES) / 100U;
}

/* Whether groups are read in the lanes for slopes. Those of sheets are not. */
static bool takes_slopes(const tit_read_frame *frame) {
    return frame->slopes != NULL && !frame->header.keeps_itself;
}

static uint64_t cost_of_batch(const direct_job *job, const batch *b) {
    const tit_read_frame *frame = &job->drawing->frames[b->frame];
    const tit_frame_header *f = &frame->header;
    const tit_area a = tit_area_of_group(f, b->groups[0]);
    const uint64_t area = (uint64_t)a.width * a.height;
    const uint64_t planes = tit_plane_count(&job->drawing->context.kinds);
    if (frame->lanes != NULL && !tit_lane_plan_suits(frame->lanes, b->count)) {
        return area * b->count * ((frame->lanes->sets != NULL) ? planes * COST_BY_SETS : COST_NUMBERS) / 100U;
    }
    if (frame->lanes != NULL) {
        const uint64_t cost = (frame->lanes->numbers != NULL && b->count > TIT_LANES) ? COST_MOST_NUMBER_LANES
                              : (frame->lanes->numbers != NULL)                       ? COST_NUMBER_LANES
                              : (frame->lanes->levels != NULL)                        ? planes * COST_LEVEL_LANES
                              : (frame->lanes->pairs != NULL)                         ? COST_PAIR_LANES
                              : (frame->lanes->sets != NULL)                          ? planes * COST_SET_LANES
                              : (b->count > TIT_LANES)                                ? planes * COST_MOST_LANES
                                                                                      : planes * COST_LANES;
        return area * cost / 100U;
    }
    if (takes_slopes(frame)) {
        return area * planes * COST_SLOPE_LANES / 100U;
    }
    if (!f->keeps_itself) {
        return (area * COST_PIXELS + bytes_of_group(frame, b->groups[0]) * COST_BYTES) / 100U;
    }
    return area * (tit_frame_is_indexed(&job->drawing->context, frame) ? COST_NUMBERS : planes * COST_SAMPLES) / 100U;
}

/* Groups that end at the right or lower edge are smaller, so those of the same kind go together where they can. */
static uint32_t edges_of_group(const tit_frame_header *f, uint32_t group) {
    return ((group % f->columns + 1U == f->columns) ? 1U : 0U) | ((group / f->columns + 1U == f->rows) ? 2U : 0U);
}

/*
 * Whether low groups should not fill up a batch of high ones. With more than one set of lanes, a row takes nearly twice
 * as long, and the low ones would have the others wait for them all the way down.
 */
static bool is_better_apart(const tit_read_frame *frame, const batch *b, uint32_t group, uint32_t left) {
    const uint32_t high = tit_area_of_group(&frame->header, b->groups[0]).height;
    const uint32_t low = tit_area_of_group(&frame->header, group).height;
    return b->count <= TIT_LANES && b->count + left > TIT_LANES && low < high - high / 3U && frame->lanes != NULL &&
           frame->lanes->pairs == NULL;
}

/* What some batches cost, and what the longest one does. */
typedef struct load {
    uint64_t total;
    uint64_t longest;
} load;

static load add_loads(load a, load b) {
    return (load){.total = a.total + b.total, .longest = (a.longest > b.longest) ? a.longest : b.longest};
}

/* The load of a frame whose batches hold up to so many groups, before anything is painted. */
static load load_of_frame(const direct_job *job, uint32_t index, uint32_t most) {
    const tit_read_frame *frame = &job->drawing->frames[index];
    const bool is_ground = frame->lanes == NULL && frame->slopes == NULL && !frame->header.keeps_itself;
    const need *n = &job->needs[index];
    load sum = {0};
    for (uint32_t i = 0; i < n->count; i += most) {
        const uint32_t left = n->count - i;
        const batch b = {.frame = index, .count = (left < most) ? left : most, .groups = {n->list[i]}};
        const uint64_t cost = is_ground ? cost_of_ground(frame, n->list[i]) : cost_of_batch(job, &b);
        sum = add_loads(sum, (load){.total = cost, .longest = cost});
    }
    return sum;
}

/* About how long threads take: as long as the longest batch, or their share of all. */
static uint64_t time_of_load(load l, uint64_t threads) {
    const uint64_t share = l.total / threads;
    return (l.longest > share) ? l.longest : share;
}

static uint32_t groups_at_once(const direct_job *job, uint32_t index) {
    const tit_read_frame *frame = &job->drawing->frames[index];
    if (takes_slopes(frame)) {
        return TIT_SLOPE_GROUPS;
    }
    return (frame->lanes != NULL) ? tit_lane_plan_groups(frame->lanes, job->needs[index].count, job->drawing->threads)
                                  : 1U;
}

/* When the last thread is done if the next one to be free always takes the next group of a frame. */
static uint64_t time_of_groups(const direct_job *job, uint32_t index) {
    const need *n = &job->needs[index];
    uint64_t busy[TIT_MAX_THREADS] = {0};
    uint64_t end = 0;
    for (uint32_t i = 0; i < n->count; ++i) {
        const batch b = {.frame = index, .count = 1U, .groups = {n->list[i]}};
        uint32_t first = 0;
        for (uint32_t t = 1; t < job->drawing->threads; ++t) {
            first = (busy[t] < busy[first]) ? t : first;
        }
        busy[first] += cost_of_batch(job, &b);
        end = (busy[first] > end) ? busy[first] : end;
    }
    return end;
}

/*
 * Whether threads that would wait for a batch of palette numbers should read its groups one by one. What this saves has
 * to be more than half of each thread's share of what it costs, and is nothing while other work takes as long anyway.
 */
static bool are_groups_apart(const direct_job *job, uint32_t index) {
    const tit_drawing *d = job->drawing;
    const tit_read_frame *frame = &d->frames[index];
    const uint64_t threads = d->threads;
    if (d->is_tight || threads == 1U || frame->lanes == NULL || frame->lanes->numbers == NULL ||
        job->needs[index].count > threads * TIT_MOST_LANES) { /* there are batches for all of them */
        return false;
    }
    load others = {0};
    for (uint32_t i = 0; i < d->count; ++i) {
        if (i != index && job->needs[i].used && (int32_t)i != job->base) {
            others = add_loads(others, load_of_frame(job, i, groups_at_once(job, i)));
        }
    }
    const load together = load_of_frame(job, index, groups_at_once(job, index));
    load apart = load_of_frame(job, index, 1U);
    apart.longest = time_of_groups(job, index);
    const uint64_t extra = (apart.total > together.total) ? (apart.total - together.total) / threads / 2U : 0U;
    return time_of_load(add_loads(apart, others), threads) + extra < time_of_load(add_loads(together, others), threads);
}

static void touch_sheet(const direct_job *job, const batch *b) {
    for (uint32_t i = 0; i < b->count; ++i) {
        const tit_area a = tit_area_of_group(&job->drawing->frames[b->frame].header, b->groups[i]);
        tit_touch_rows(job->sheets[b->frame], a.top, a.top + a.height);
    }
}

/* What is drawn of the groups of a batch. */
static void find_parts(const direct_job *job, const batch *b, tit_area parts[TIT_MOST_LANES]) {
    for (uint32_t i = 0; i < b->count; ++i) {
        parts[i] = group_part(&job->drawing->frames[b->frame], &job->needs[b->frame], b->groups[i]);
    }
}

/* Reads the colours of a frame without turns, if that was put off, and makes what its numbers stand for. */
static titellus_status read_colours(const direct_job *job, uint32_t index) {
    tit_read_frame *frame = &job->drawing->frames[index];
    const titellus_status status = tit_frame_read_late(&job->drawing->context, frame);
    return (status == TITELLUS_OK && frame->header.keeps_itself) ? tit_sheet_mix(&job->drawing->context, frame)
                                                                 : status;
}

/* A frame with palette numbers gets turns when its batches are sets for them. */
static titellus_status list_batches(direct_job *job, uint32_t index) {
    tit_read_frame *frame = &job->drawing->frames[index];
    const need *n = &job->needs[index];
    const uint32_t most = are_groups_apart(job, index) ? 1U : groups_at_once(job, index);
    const bool has_turns = frame->lanes != NULL && frame->lanes->numbers != NULL &&
                           (most > 1U || !frame->header.keeps_itself); /* few groups of a sheet are read one by one */
    const uint32_t before = job->count;
    batch *b = NULL;
    uint32_t left = n->count;
    for (uint32_t kind = 0; kind < 4U; ++kind) {
        for (uint32_t i = 0; i < n->count; ++i) {
            const uint32_t group = n->list[i];
            const bool is_there = frame->header.keeps_itself && frame->mixes[group] != TIT_MIX_NONE;
            if (is_there || edges_of_group(&frame->header, group) != kind) {
                continue;
            }
            if (b == NULL || b->count == most || is_better_apart(frame, b, group, left)) {
                b = &job->batches[job->count++];
                *b = (batch){.frame = index};
                job->turns[index].count += has_turns ? 1U : 0U;
            }
            b->groups[b->count++] = group;
            left -= 1U;
        }
    }
    /* The colours of a batch that has them for itself are its own work, too. */
    job->turns[index].brings_colours = !has_turns && frame->is_late && job->count - before == 1U;
    return (has_turns || job->turns[index].brings_colours) ? TITELLUS_OK : read_colours(job, index);
}

static void start_turn(void *context, uint32_t set, tit_number_target targets[TIT_LANES]) {
    const frame_turns *t = context;
    const direct_job *job = t->job;
    const batch *b = &job->batches[t->batches[set]];
    const tit_read_frame *frame = &job->drawing->frames[b->frame];
    if (frame->header.keeps_itself) {
        touch_sheet(job, b);
        tit_sheet_aim(frame, b->groups, b->count, targets);
        return;
    }
    tit_area parts[TIT_MOST_LANES];
    find_parts(job, b, parts);
    tit_direct_aim(job->direct, b->groups, parts, b->count, targets);
}

static titellus_status finish_turn(void *context, uint32_t set, const bool done[TIT_LANES]) {
    const frame_turns *t = context;
    const direct_job *job = t->job;
    const batch *b = &job->batches[t->batches[set]];
    const tit_drawing *d = job->drawing;
    titellus_status status;
    if (d->frames[b->frame].header.keeps_itself) {
        status = tit_sheet_finish(&d->context, &d->frames[b->frame], b->groups, b->count, done);
    } else {
        tit_area parts[TIT_MOST_LANES];
        find_parts(job, b, parts);
        status = tit_direct_finish(job->direct, b->groups, parts, b->count, done);
    }
    job->states[t->batches[set]].is_done = true;
    return status;
}

/* Makes the sorted batches of some frames sets of their turns. */
static titellus_status open_turns(direct_job *job) {
    const tit_drawing *d = job->drawing;
    tit_guard *guard = d->context.guard;
    for (uint32_t i = 0; i < d->count; ++i) {
        frame_turns *t = &job->turns[i];
        tit_read_frame *frame = &d->frames[i];
        if (t->count == 0U) {
            continue;
        }
        t->job = job;
        t->sets = tit_guard_alloc(guard, t->count, sizeof *t->sets);
        t->batches = tit_guard_alloc(guard, t->count, sizeof *t->batches);
        if (t->sets == NULL || t->batches == NULL) {
            return tit_guard_status(guard);
        }
        uint32_t count = 0;
        for (uint32_t k = 0; k < job->count; ++k) {
            batch *b = &job->batches[k];
            if (b->frame == i) {
                b->set = count;
                t->sets[count] = (tit_turns_set){.groups = b->groups, .count = b->count};
                t->batches[count++] = k;
            }
        }
        tit_tint_kind kind = {.is_ink = false};
        memcpy(kind.planes, job->direct->planes, sizeof kind.planes);
        kind = frame->header.keeps_itself ? tit_sheet_tint_kind(frame) : kind;
        const tit_turns_way way = {.context = t, .start = start_turn, .finish = finish_turn};
        t->turns = tit_turns_open(&d->context, frame, t->sets, t->count, &kind, &way);
        if (t->turns == NULL) {
            return tit_guard_status(guard);
        }
    }
    return TITELLUS_OK;
}

/* Lets threads hand the first batches on to each other, for which these have their last order and know their turns. */
static titellus_status open_relay(direct_job *job, uint32_t count) {
    const tit_drawing *d = job->drawing;
    const titellus_status status = open_turns(job);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_relay_piece *pieces = tit_guard_calloc(d->context.guard, (size_t)count + 1U, sizeof *pieces);
    if (pieces == NULL) {
        return tit_guard_status(d->context.guard);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const batch *b = &job->batches[i];
        pieces[i].left = b->cost + 1U;
        pieces[i].kind = (job->turns[b->frame].turns != NULL) ? b->frame + 1U : 0U;
    }
    job->relay = (tit_relay){.pieces = pieces,
                             .count = count,
                             .threads = (d->pool != NULL) ? tit_pool_threads(d->pool) : 1U,
                             .keeps = d->is_tight};
    tit_relay_open(&job->relay);
    return TITELLUS_OK;
}

static void close_relay(direct_job *job) {
    const tit_drawing *d = job->drawing;
    if (job->relay.pieces != NULL) {
        for (uint32_t i = 0; i < job->relay.count; ++i) {
            if (job->states[i].photo != NULL) {
                tit_lanes_close(d->context.guard, job->states[i].photo);
                tit_guard_free(d->context.guard, job->states[i].photo);
            }
        }
        tit_relay_close(&job->relay);
        tit_guard_free(d->context.guard, job->relay.pieces);
    }
    for (uint32_t i = 0; job->turns != NULL && i < d->count; ++i) {
        tit_turns_close(job->turns[i].turns);
        tit_guard_free(d->context.guard, job->turns[i].sets);
        tit_guard_free(d->context.guard, job->turns[i].batches);
    }
    tit_guard_free(d->context.guard, job->turns);
}

static int compare_costs(const void *a, const void *b) {
    const batch *x = a;
    const batch *y = b;
    return (x->cost < y->cost) ? 1 : (x->cost > y->cost) ? -1 : 0;
}

/* What a batch pays for the colours that it has to read. */
static uint64_t cost_of_colours(const direct_job *job, uint32_t index) {
    const tit_modular *m = &job->drawing->frames[index].shared;
    const bool has_some = job->turns[index].brings_colours && m->meta > 0U;
    return has_some ? (uint64_t)m->planes[0].width * m->planes[0].height * COST_COLOURS / 100U : 0U;
}

/* Whether a thread can lay a batch aside for another one. */
static bool is_handed_on(const direct_job *job, const batch *b) {
    const tit_lane_plan *lanes = job->drawing->frames[b->frame].lanes;
    return job->turns[b->frame].count > 0U || (lanes != NULL && lanes->numbers == NULL && lanes->pairs == NULL &&
                                               lanes->sets == NULL && lanes->levels == NULL);
}

/* Starts threads if there is enough to do for them, and puts the longest work of the first batches first. */
static titellus_status share_batches(direct_job *job, uint32_t to_sort, uint32_t most) {
    tit_drawing *d = job->drawing;
    uint64_t cost = 0;
    for (uint32_t i = 0; i < job->count; ++i) {
        batch *b = &job->batches[i];
        b->cost = cost_of_batch(job, b) + cost_of_colours(job, b->frame);
        cost += b->cost;
        b->cost *= is_handed_on(job, b) ? 1U : 2U; /* the others can fill up what it leaves */
    }
    uint64_t threads = 1U + cost / COST_THREAD;
    threads = (threads > d->threads) ? d->threads : threads;
    threads = (threads > most) ? most : threads;
    const titellus_status status = start_threads(d, job->direct->output, (uint32_t)threads);
    if (status == TITELLUS_OK && d->pool != NULL) {
        qsort(job->batches, to_sort, sizeof *job->batches, compare_costs);
    }
    return status;
}

/* Reads some rows of a batch that lanes read, and stores all of them when they are there. */
static titellus_status go_on_with_photo(direct_job *job, uint32_t index, uint64_t *left) {
    const tit_drawing *d = job->drawing;
    const batch *b = &job->batches[index];
    batch_state *state = &job->states[index];
    tit_read_frame *frame = &d->frames[b->frame];
    titellus_status status = TITELLUS_OK;
    if (state->photo == NULL) {
        state->photo = tit_guard_calloc(d->context.guard, 1U, sizeof *state->photo);
        if (state->photo == NULL) {
            return tit_guard_status(d->context.guard);
        }
        state->photo->count = b->count;
        memcpy(state->photo->groups, b->groups, sizeof b->groups);
        status = tit_lanes_begin(&d->context, frame, frame->lanes, state->photo);
    }
    tit_lane_batch *photo = state->photo;
    if (status == TITELLUS_OK && photo->left > 0U) {
        status = tit_lanes_go_on(d->context.guard, photo, (job->relay.threads > 1U) ? PHOTO_ROWS : photo->left);
    }
    *left = photo->left * (b->cost / (photo->height * tit_plane_count(&d->context.kinds) + 1U) + 1U);
    if (status != TITELLUS_OK || *left > 0U) {
        return status;
    }
    if (frame->header.keeps_itself) {
        touch_sheet(job, b);
        status = tit_sheet_store(&d->context, frame, photo);
    } else {
        tit_area parts[TIT_MOST_LANES];
        find_parts(job, b, parts);
        status = tit_direct_store(job->direct, parts, photo);
    }
    tit_lanes_close(d->context.guard, photo);
    tit_guard_free(d->context.guard, photo);
    state->photo = NULL;
    return status;
}

static titellus_status read_batch(const direct_job *job, const batch *b) {
    const tit_drawing *d = job->drawing;
    if (d->frames[b->frame].header.keeps_itself) {
        touch_sheet(job, b);
        return tit_sheet_read(&d->context, &d->frames[b->frame], b->groups, b->count);
    }
    tit_area parts[TIT_MOST_LANES];
    find_parts(job, b, parts);
    return tit_direct_draw_photo(job->direct, b->groups, parts, b->count);
}

/* Reads the colours of a frame that has turns, unless another thread does. */
static void prepare_turns(direct_job *job, uint32_t frame) {
    if (job->turns[frame].turns != NULL && tit_turns_prepare(job->turns[frame].turns)) {
        tit_relay_wake(&job->relay);
    }
}

/* Goes on with one batch, or with two that have turns. */
static titellus_status work_on(direct_job *job, const uint32_t *taken, uint32_t count) {
    const batch *b = &job->batches[taken[0]];
    const tit_read_frame *frame = &job->drawing->frames[b->frame];
    tit_relay_piece *pieces = job->relay.pieces;
    tit_turns *turns = job->turns[b->frame].turns;
    if (turns != NULL) {
        prepare_turns(job, b->frame);
        uint32_t sets[TIT_RELAY_PAIR];
        tit_turns_rest rest[TIT_RELAY_PAIR];
        for (uint32_t i = 0; i < count; ++i) {
            sets[i] = job->batches[taken[i]].set;
        }
        const titellus_status status = tit_turns_go_on(turns, sets, count, rest);
        for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
            pieces[taken[i]].left = rest[i].parts * (job->batches[taken[i]].cost / TIT_TURN_PARTS + 1U);
            pieces[taken[i]].gate = rest[i].waits ? tit_turns_gate(turns) : NULL;
        }
        return status;
    }
    titellus_status status = TITELLUS_OK;
    if (job->turns[b->frame].brings_colours) {
        job->turns[b->frame].brings_colours = false;
        status = read_colours(job, b->frame);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    if (frame->lanes != NULL && tit_lane_plan_suits(frame->lanes, b->count)) {
        status = go_on_with_photo(job, taken[0], &pieces[taken[0]].left);
    } else {
        status = read_batch(job, b);
        pieces[taken[0]].left = 0;
    }
    job->states[taken[0]].is_done = pieces[taken[0]].left == 0U;
    return status;
}

/* Works on the batches up to this one until there is nothing left for this thread. */
static void draw_batch(void *context, uint32_t worker, uint32_t index) {
    direct_job *job = context;
    const tit_drawing *d = job->drawing;
    tit_guard *guard = d->context.guard;
    (void)worker;
    for (uint32_t i = 0; i < d->count && !d->is_tight; ++i) { /* which keeps the colours of all frames at a time */
        prepare_turns(job, i);
    }
    uint32_t taken[TIT_RELAY_PAIR];
    for (uint32_t count = tit_relay_take(&job->relay, index, taken, 0U); count > 0U;
         count = tit_relay_take(&job->relay, index, taken, count)) {
        const titellus_status status = job->failed ? TITELLUS_OK : work_on(job, taken, count);
        if (status != TITELLUS_OK) {
            tit_guard_fail(guard, status);
        }
        if (job->failed || tit_guard_status(guard) != TITELLUS_OK) {
            tit_relay_end(&job->relay);
        }
        tit_relay_give(&job->relay, taken, count);
    }
}

/* Lets threads share out the clearing of a sheet's memory, unless some of its groups have been read already. */
static titellus_status open_sheet_memory(const direct_job *job, uint32_t index) {
    const tit_read_frame *frame = &job->drawing->frames[index];
    const tit_frame_header *f = &frame->header;
    const size_t row = 2U * tit_ink_stride(frame);
    for (uint32_t i = 0; i < tit_frame_groups(f); ++i) {
        if (frame->mixes[i] != TIT_MIX_NONE) {
            return TITELLUS_OK;
        }
    }
    job->sheets[index] = tit_touch_open(job->drawing->context.guard, frame->ink, (ptrdiff_t)row, f->height);
    return (job->sheets[index] != NULL) ? TITELLUS_OK : tit_guard_status(job->drawing->context.guard);
}

/* Makes room for all sheets that the last frame takes patches from. */
static titellus_status open_sheets(const direct_job *job, size_t *groups) {
    tit_drawing *d = job->drawing;
    for (uint32_t i = 0; i < d->count; ++i) {
        tit_read_frame *frame = &d->frames[i];
        if (!job->needs[i].used || (int32_t)i == job->base) {
            continue;
        }
        *groups += job->needs[i].count;
        if (i + 1U == d->count) {
            break;
        }
        titellus_status status = tit_frame_is_indexed(&d->context, frame) ? TITELLUS_OK : complete_frame(d, frame);
        if (status == TITELLUS_OK) {
            status = tit_sheet_reserve(&d->context, job->direct->planes, (uint32_t)job->direct->output->step_x, frame);
        }
        if (status == TITELLUS_OK && d->threads > 1U && !d->is_alone) {
            status = open_sheet_memory(job, i);
        }
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

/* Notes which batch each group of a sheet is in, or none when that is behind all of them. */
static titellus_status place_groups(const direct_job *job, uint32_t batches) {
    const tit_drawing *d = job->drawing;
    for (uint32_t i = 0; i < batches; ++i) {
        const batch *b = &job->batches[i];
        const uint32_t groups = tit_frame_groups(&d->frames[b->frame].header);
        if (job->places[b->frame] == NULL) {
            job->places[b->frame] = tit_guard_alloc(d->context.guard, groups, sizeof *job->places[0]);
            if (job->places[b->frame] == NULL) {
                return tit_guard_status(d->context.guard);
            }
            memset(job->places[b->frame], 0xFF, groups * sizeof *job->places[0]);
        }
        for (uint32_t k = 0; k < b->count; ++k) {
            job->places[b->frame][b->groups[k]] = i;
        }
    }
    return TITELLUS_OK;
}

static bool is_piece_done(void *context, uint32_t piece) {
    const direct_job *job = context;
    return job->states[piece].is_done;
}

static uint64_t cost_of_piece(void *context, uint32_t piece) {
    const direct_job *job = context;
    return job->batches[piece].cost;
}

/* The batches that a source of patches is read in. A large one just asks for all. */
static uint64_t needs_of_source(void *context, const tit_patch_source *s) {
    enum { MOST_GROUPS = 64 };
    const direct_job *job = context;
    const tit_drawing *d = job->drawing;
    const int32_t index = d->frames[d->count - 1U].slots[s->slot];
    const uint32_t *places = (index != TIT_NO_FRAME) ? job->places[index] : NULL;
    if (places == NULL) {
        return 0U; /* all of it has been read before, or is copied by the player of recordings */
    }
    const tit_frame_header *f = &d->frames[index].header;
    const uint32_t left = s->left / f->group_dim;
    const uint32_t top = s->top / f->group_dim;
    const uint32_t columns = (s->left + s->width - 1U) / f->group_dim - left + 1U;
    const uint32_t rows = (s->top + s->height - 1U) / f->group_dim - top + 1U;
    uint64_t needs = 0;
    if ((uint64_t)columns * rows > MOST_GROUPS) {
        for (uint32_t i = 0; i < job->sheet_batches; ++i) {
            needs |= tit_page_piece(i);
        }
        return needs;
    }
    for (uint32_t i = 0; i < columns * rows; ++i) {
        const uint32_t place = places[(top + i / columns) * f->columns + left + i % columns];
        needs |= (place < job->sheet_batches) ? tit_page_piece(place) : 0U;
    }
    return needs;
}

/* Draws the sheets and the last frame side by side. */
static titellus_status draw_batches(direct_job *job) {
    tit_drawing *d = job->drawing;
    const uint32_t last = d->count - 1U;
    size_t groups = 0;
    titellus_status status = open_sheets(job, &groups);
    if (status != TITELLUS_OK) {
        return status;
    }
    job->batches = tit_guard_alloc(d->context.guard, groups + 1U, sizeof *job->batches);
    job->states = tit_guard_calloc(d->context.guard, groups + 1U, sizeof *job->states);
    if (job->batches == NULL || job->states == NULL) {
        return tit_guard_status(d->context.guard);
    }
    for (uint32_t i = 0; i < last && status == TITELLUS_OK; ++i) {
        if (job->needs[i].used && (int32_t)i != job->base) {
            status = list_batches(job, i);
        }
    }
    const uint32_t sheets = job->count;
    status = (status == TITELLUS_OK) ? list_batches(job, last) : status;
    if (status != TITELLUS_OK) {
        return status;
    }
    if (d->frames[last].lanes != NULL || d->frames[last].slopes != NULL) {
        status = share_batches(job, job->count, job->count);
        status = (status == TITELLUS_OK) ? open_relay(job, job->count) : status;
        job->direct->touch = d->touch;
        if (status == TITELLUS_OK && d->pool != NULL && d->context.guard->is_brief) {
            tit_pool_run_last(d->pool, job->count, draw_batch, job);
            return tit_guard_status(d->context.guard);
        }
        return (status == TITELLUS_OK) ? run(d, job->count, draw_batch, job) : status;
    }
    /* How much of the ground is there at once depends on the order in which its groups are read. */
    status = share_batches(job, sheets, d->is_tight ? 1U : UINT32_MAX);
    job->sheet_batches = sheets;
    status = (status == TITELLUS_OK) ? open_relay(job, sheets) : status;
    if (status == TITELLUS_OK) {
        status = place_groups(job, sheets);
    }
    const tit_page page = {
        .direct = job->direct,
        .below = job->below,
        .area = area_on_frame(&d->frames[last].header, job->needs[last].area),
        .pieces = {.count = sheets,
                   .context = job,
                   .run = draw_batch,
                   .is_done = is_piece_done,
                   .cost = cost_of_piece,
                   .cost_of_ground = cost_of_ground,
                   .needs = needs_of_source},
        .failed = &job->failed,
        .touch = d->touch,
        .is_last = d->context.guard->is_brief,
    };
    return (status == TITELLUS_OK) ? tit_page_draw(&page, d->is_tight ? NULL : d->pool) : status;
}

/* The frame that the last one is added to as it is, or TIT_NO_FRAME when it is made in another way. */
static int32_t find_base(const tit_drawing *d) {
    const tit_read_frame *last = &d->frames[d->count - 1U];
    const tit_frame_header *f = &last->header;
    const tit_plane_kinds *k = &d->context.kinds;
    if (!f->covers || f->blends == NULL) {
        return TIT_NO_FRAME;
    }
    const int32_t index = last->slots[f->blends[0].source];
    for (uint32_t i = 0; i < tit_plane_count(k); ++i) {
        if (blend_mode(f, k, i) != TIT_BLEND_ADD || blend_source(last, k, i) != index) {
            return TIT_NO_FRAME;
        }
    }
    if (index == TIT_NO_FRAME) {
        return TIT_NO_FRAME;
    }
    const tit_read_frame *base = &d->frames[index];
    const tit_frame_header *b = &base->header;
    const bool same_place = b->left == f->left && b->top == f->top && b->width == f->width && b->height == f->height;
    const bool is_plain = !b->keeps_itself && base->patches.count == 0U && base->kept == NULL && hides_all(b, k);
    return (same_place && is_plain && b->group_dim == f->group_dim) ? index : TIT_NO_FRAME;
}

/* Whether the last frame can go the short way, with all that it takes patches from. */
static bool are_sheets_plain(const tit_drawing *d, const need *needs, int32_t base) {
    for (uint32_t i = 0; i + 1U < d->count; ++i) {
        const tit_read_frame *frame = &d->frames[i];
        if (needs[i].used && (int32_t)i != base &&
            (!frame->header.keeps_itself || frame->patches.count > 0U || frame->kept != NULL)) {
            return false;
        }
    }
    return base != TIT_NO_FRAME || hides_all(&d->frames[d->count - 1U].header, &d->context.kinds);
}

/* done stays false when all has to be drawn the general way. */
static titellus_status draw_shortly(tit_drawing *d, const need *needs, const tit_output *output, bool *done) {
    *done = false;
    const int32_t base = find_base(d);
    if (!are_sheets_plain(d, needs, base)) {
        return TITELLUS_OK;
    }
    tit_direct direct = {0};
    tit_direct below = {.usable = true};
    titellus_status status = tit_direct_open(&d->context, d->frames, d->count - 1U, output, false, &direct);
    if (status == TITELLUS_OK && base != TIT_NO_FRAME) {
        status = tit_direct_open(&d->context, d->frames, (uint32_t)base, output, true, &below);
        below.usable =
            below.usable && d->frames[d->count - 1U].lanes == NULL && d->frames[d->count - 1U].slopes == NULL;
    }
    if (status == TITELLUS_OK && direct.usable && below.usable) {
        direct_job job = {
            .drawing = d,
            .needs = needs,
            .direct = &direct,
            .base = base,
            .below = (base != TIT_NO_FRAME) ? &below : NULL,
            .sheets = tit_guard_calloc(d->context.guard, d->count, sizeof *job.sheets),
            .places = tit_guard_calloc(d->context.guard, d->count, sizeof *job.places),
            .turns = tit_guard_calloc(d->context.guard, d->count, sizeof *job.turns),
        };
        const bool has_lists = job.sheets != NULL && job.places != NULL && job.turns != NULL;
        status = has_lists ? draw_batches(&job) : tit_guard_status(d->context.guard);
        for (uint32_t i = 0; i < d->count && has_lists; ++i) {
            tit_touch_close(d->context.guard, job.sheets[i]);
            tit_guard_free(d->context.guard, job.places[i]);
        }
        tit_guard_free(d->context.guard, job.sheets);
        tit_guard_free(d->context.guard, job.places);
        close_relay(&job);
        tit_guard_free(d->context.guard, job.batches);
        tit_guard_free(d->context.guard, job.states);
        *done = !job.failed;
    }
    tit_direct_close(&direct);
    tit_direct_close(&below);
    return status;
}

/* Draws from frames of which some may be open already. */
static titellus_status draw(tit_drawing *d, need *needs, const tit_output *output) {
    titellus_status status = plan(d, output->area, needs);
    bool done = false;
    if (status == TITELLUS_OK) {
        status = draw_shortly(d, needs, output, &done);
    }
    if (status != TITELLUS_OK || done) {
        return status;
    }
    const uint64_t threads = 1U + (uint64_t)output->area.width * output->area.height / PIXELS_PER_THREAD;
    status = start_threads(d, output, (threads > d->threads) ? d->threads : (uint32_t)threads);
    for (uint32_t i = 0; i < d->count && status == TITELLUS_OK; ++i) {
        if (needs[i].used) {
            status = tit_frame_read_late(&d->context, &d->frames[i]);
            status = (status == TITELLUS_OK) ? draw_frame(d, i, needs, output) : status;
        }
    }
    return status;
}

titellus_status tit_draw(tit_drawing *drawing, const tit_output *output) {
    tit_guard *guard = drawing->context.guard;
    titellus_status status = open_frames(drawing, output); /* first, since threads take a while to start */
    need *needs = (status == TITELLUS_OK) ? tit_guard_calloc(guard, drawing->count, sizeof *needs) : NULL;
    if (needs != NULL) {
        status = draw(drawing, needs, output);
    } else if (status == TITELLUS_OK) {
        status = tit_guard_status(guard);
    }
    stop_touching(drawing);
    tit_touch_close(guard, drawing->touch);
    drawing->touch = NULL;
    for (uint32_t i = 0; i < drawing->count; ++i) {
        if (needs != NULL) {
            tit_guard_free(guard, needs[i].groups);
            tit_guard_free(guard, needs[i].list);
        }
        if (status != TITELLUS_OK) { /* what was left half done is of no use to the next part */
            tit_frame_reset(guard, &drawing->frames[i], tit_plane_count(&drawing->context.kinds));
        }
    }
    tit_guard_free(guard, needs);
    return status;
}
