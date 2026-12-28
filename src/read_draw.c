#include "read_draw.h"

#include <stdlib.h>

#include "read_direct.h"
#include "read_sheet.h"

enum {
    PIXELS_PER_THREAD = 1 << 15, /* on the general way */
    LARGE_FRONT = 1000, /* bytes in front of a frame's groups, from which another thread may as well open it */
    PIECE_BANDS = 4,
};

/* What the kinds of groups cost, in nanoseconds for a hundred samples or bytes, and what a thread has to save. */
enum {
    COST_LANES = 6500, /* for a sample of all lanes */
    COST_MOST_LANES = 11000, /* of twice as many */
    COST_LEVEL_LANES = 2200,
    COST_PAIR_LANES = 7000,
    COST_NUMBER_LANES = 5000,
    COST_NUMBERS = 1500,
    COST_SAMPLES = 4000,
    COST_PIXELS = 70, /* of the last frame */
    COST_BYTES = 5000,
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

static titellus_status open_frame(const tit_drawing *d, tit_read_frame *frame) {
    const tit_frame_header *slots[TIT_SLOTS] = {NULL};
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        slots[i] = (frame->slots[i] == TIT_NO_FRAME) ? NULL : &d->frames[frame->slots[i]].header;
    }
    return tit_frame_open(&d->context, slots, frame);
}

/* Lists the groups of a frame that are to be drawn, and asks earlier frames for what they need. */
static titellus_status plan_frame(const tit_drawing *d, need *needs, uint32_t index) {
    tit_read_frame *frame = &d->frames[index];
    const tit_frame_header *f = &frame->header;
    need *n = &needs[index];
    const tit_plane_kinds *k = &d->context.kinds;
    titellus_status status = frame->opened ? TITELLUS_OK : open_frame(d, frame);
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

/* Lets up to this many threads work from here on. */
static titellus_status start_threads(tit_drawing *d, uint32_t threads) {
    if (threads <= 1U || (d->pool != NULL && tit_pool_threads(d->pool) >= threads)) {
        return TITELLUS_OK;
    }
    tit_pool_close(d->pool);
    tit_drawing_open_heap(d);
    d->pool = (d->heap != NULL) ? tit_pool_open(threads, threads, d->heap) : NULL;
    return (d->pool == NULL) ? TITELLUS_NO_MEMORY : TITELLUS_OK;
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
    uint32_t frames[TIT_SLOTS + 1];
    uint32_t count;
} early_job;

static void add_early(early_job *job, int32_t frame) {
    const tit_read_frame *f = (frame == TIT_NO_FRAME) ? NULL : &job->drawing->frames[frame];
    bool wanted = f != NULL && !f->opened && f->header.sections[0].size >= LARGE_FRONT;
    for (uint32_t i = 0; i < job->count; ++i) {
        wanted = wanted && job->frames[i] != (uint32_t)frame;
    }
    if (wanted) {
        job->frames[job->count++] = (uint32_t)frame;
    }
}

/* A frame that fails is left closed: if it is needed, opening it again gives the reason. */
static void open_early(void *context, uint32_t worker, uint32_t index) {
    const early_job *job = context;
    const tit_drawing *d = job->drawing;
    tit_read_frame *frame = &d->frames[job->frames[index]];
    (void)worker;
    if (open_frame(d, frame) != TITELLUS_OK) {
        tit_frame_reset(d->context.guard, frame, tit_plane_count(&d->context.kinds));
    }
}

/* When all of a picture is drawn, its sheets are most likely needed, and several threads can open them side by side. */
static titellus_status open_frames(tit_drawing *d, tit_area area) {
    const tit_read_frame *last = &d->frames[d->count - 1U];
    const tit_frame_header *f = &last->header;
    early_job job = {.drawing = d};
    if (d->threads <= 1U || !f->has_patches || !f->covers || area.width < f->width || area.height < f->height) {
        return TITELLUS_OK;
    }
    add_early(&job, (int32_t)d->count - 1);
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        add_early(&job, last->slots[i]);
    }
    if (job.count < 2U) {
        return TITELLUS_OK;
    }
    const uint64_t cost = (uint64_t)area.width * area.height * COST_PIXELS + (uint64_t)d->context.size * COST_BYTES;
    const uint64_t threads = 1U + cost / 100U / COST_THREAD;
    const titellus_status status = start_threads(d, (threads > d->threads) ? d->threads : (uint32_t)threads);
    return (status == TITELLUS_OK) ? run(d, job.count, open_early, &job) : status;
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
    titellus_status status = TITELLUS_OK;
    if (frame->here < frame->shared.count) {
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
} batch;

/* Bands of a group whose patches are put on by one thread. */
typedef struct band_piece {
    const tit_direct_group *group;
    uint32_t first;
    uint32_t last; /* the one behind */
} band_piece;

/* The work of drawing the short way. */
typedef struct direct_job {
    tit_drawing *drawing;
    const need *needs;
    const tit_direct *direct;
    const tit_direct *below; /* what is added to each group, or null */
    int32_t base; /* the frame of that, or TIT_NO_FRAME */
    batch *batches;
    uint32_t count;
    tit_direct_group *groups; /* those of the last frame that are drawn before their patches, or null */
    band_piece *pieces;
    _Atomic bool failed; /* to fit the short way */
} direct_job;

static uint64_t cost_of_batch(const direct_job *job, const batch *b) {
    const tit_read_frame *frame = &job->drawing->frames[b->frame];
    const tit_frame_header *f = &frame->header;
    const tit_area a = tit_area_of_group(f, b->groups[0]);
    const uint64_t area = (uint64_t)a.width * a.height;
    const uint64_t planes = tit_plane_count(&job->drawing->context.kinds);
    if (frame->lanes != NULL) {
        const uint64_t cost = (frame->lanes->numbers != NULL)  ? COST_NUMBER_LANES
                              : (frame->lanes->levels != NULL) ? planes * COST_LEVEL_LANES
                              : (frame->lanes->pairs != NULL)  ? COST_PAIR_LANES
                              : (b->count > TIT_LANES)         ? planes * COST_MOST_LANES
                                                               : planes * COST_LANES;
        return area * cost / 100U;
    }
    if (!f->keeps_itself) {
        const uint64_t bytes = frame->local ? f->sections[2U + tit_frame_low_groups(f) + b->groups[0]].size : 0U;
        return (area * COST_PIXELS + bytes * COST_BYTES) / 100U;
    }
    return area * ((frame->tints != NULL) ? COST_NUMBERS : planes * COST_SAMPLES) / 100U;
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

static void list_batches(direct_job *job, uint32_t index) {
    const tit_read_frame *frame = &job->drawing->frames[index];
    const need *n = &job->needs[index];
    const uint32_t most =
        (frame->lanes != NULL) ? tit_lane_plan_groups(frame->lanes, n->count, job->drawing->threads) : 1U;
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
            }
            b->groups[b->count++] = group;
            left -= 1U;
        }
    }
}

static int compare_costs(const void *a, const void *b) {
    const batch *x = a;
    const batch *y = b;
    return (x->cost < y->cost) ? 1 : (x->cost > y->cost) ? -1 : 0;
}

/* Starts threads if there is enough to do for them, and puts the longest work first. */
static titellus_status share_batches(direct_job *job) {
    tit_drawing *d = job->drawing;
    uint64_t cost = 0;
    for (uint32_t i = 0; i < job->count; ++i) {
        job->batches[i].cost = cost_of_batch(job, &job->batches[i]);
        cost += job->batches[i].cost;
    }
    uint64_t threads = 1U + cost / COST_THREAD;
    threads = (threads > d->threads) ? d->threads : threads;
    threads = (threads > job->count) ? job->count : threads;
    const titellus_status status = start_threads(d, (uint32_t)threads);
    if (status == TITELLUS_OK && d->pool != NULL) {
        qsort(job->batches, job->count, sizeof *job->batches, compare_costs);
    }
    return status;
}

/* Sets the flag and never clears it, whatever other threads find at the same time. */
static void note_fit(direct_job *job, bool fits) {
    if (!fits) {
        job->failed = true;
    }
}

/* Adds what the frame below a page holds. */
static titellus_status add_below(direct_job *job, uint32_t group, tit_area part) {
    tit_direct_group g;
    bool done = false;
    titellus_status status = tit_direct_open_group(job->below, group, part, &g);
    if (status == TITELLUS_OK) {
        status = tit_direct_draw(&g, false, &done);
        note_fit(job, done);
    }
    tit_direct_close_group(&g);
    return status;
}

static titellus_status draw_page_group(direct_job *job, uint32_t group, tit_area part) {
    bool done;
    if (job->groups != NULL) {
        tit_direct_group *g = &job->groups[group];
        titellus_status status = tit_direct_open_group(job->direct, group, part, g);
        if (status == TITELLUS_OK) {
            status = tit_direct_draw(g, false, &done);
            note_fit(job, done);
        }
        return status;
    }
    tit_direct_group g;
    titellus_status status = tit_direct_open_group(job->direct, group, part, &g);
    if (status == TITELLUS_OK) {
        status = tit_direct_draw(&g, true, &done);
        note_fit(job, done);
    }
    tit_direct_close_group(&g);
    return status;
}

static void draw_batch(void *context, uint32_t worker, uint32_t index) {
    direct_job *job = context;
    const tit_drawing *d = job->drawing;
    const batch *b = &job->batches[index];
    tit_read_frame *frame = &d->frames[b->frame];
    (void)worker;
    if (job->failed || tit_guard_status(d->context.guard) != TITELLUS_OK) {
        return;
    }
    titellus_status status;
    if (frame->header.keeps_itself) {
        status = tit_sheet_read(&d->context, frame, b->groups, b->count);
    } else {
        tit_area parts[TIT_MOST_LANES];
        for (uint32_t i = 0; i < b->count; ++i) {
            parts[i] = group_part(frame, &job->needs[b->frame], b->groups[i]);
        }
        status = (frame->lanes != NULL) ? tit_direct_draw_photo(job->direct, b->groups, parts, b->count)
                                        : draw_page_group(job, b->groups[0], parts[0]);
        if (status == TITELLUS_OK && job->below != NULL) {
            status = add_below(job, b->groups[0], parts[0]);
        }
    }
    if (status != TITELLUS_OK) {
        tit_guard_fail(d->context.guard, status);
    }
}

static void put_piece(void *context, uint32_t worker, uint32_t index) {
    direct_job *job = context;
    const band_piece *p = &job->pieces[index];
    (void)worker;
    for (uint32_t band = p->first; band < p->last && !job->failed; ++band) {
        note_fit(job, tit_direct_put_patches(p->group, band));
    }
}

/* Puts the patches on groups that were drawn without them. */
static titellus_status put_pieces(direct_job *job, uint32_t groups) {
    const tit_drawing *d = job->drawing;
    uint32_t count = 0;
    for (uint32_t round = 0; round < 2U; ++round) {
        count = 0;
        for (uint32_t i = 0; i < groups; ++i) {
            const tit_direct_group *g = &job->groups[i];
            const uint32_t bands = (g->first != NULL) ? tit_divide_up(g->part.height, TIT_DIRECT_BAND) : 0U;
            for (uint32_t b = 0; b < bands; b += PIECE_BANDS) {
                if (round == 1U) {
                    const uint32_t last = b + PIECE_BANDS;
                    job->pieces[count] = (band_piece){.group = g, .first = b, .last = (last < bands) ? last : bands};
                }
                count += 1U;
            }
        }
        if (round == 0U) {
            job->pieces = tit_guard_alloc(d->context.guard, (size_t)count + 1U, sizeof *job->pieces);
            if (job->pieces == NULL) {
                return tit_guard_status(d->context.guard);
            }
        }
    }
    return run(d, count, put_piece, job);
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
            status = tit_sheet_reserve(&d->context, job->direct->planes, frame);
        }
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

/* One thread puts patches on rows while these are in its cache; several draw sheets and the last frame side by side. */
static titellus_status draw_batches(direct_job *job) {
    tit_drawing *d = job->drawing;
    tit_guard *guard = d->context.guard;
    const uint32_t last = d->count - 1U;
    size_t groups = 0;
    titellus_status status = open_sheets(job, &groups);
    if (status != TITELLUS_OK) {
        return status;
    }
    job->batches = tit_guard_alloc(guard, groups + 1U, sizeof *job->batches);
    if (job->batches == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = 0; i <= last; ++i) {
        if (job->needs[i].used && (int32_t)i != job->base) {
            list_batches(job, i);
        }
    }
    status = share_batches(job);
    const uint32_t last_groups = tit_frame_groups(&d->frames[last].header);
    if (status == TITELLUS_OK && d->pool != NULL && d->frames[last].patches.count > 0U) {
        job->groups = tit_guard_calloc(guard, last_groups, sizeof *job->groups);
        status = tit_guard_status(guard);
    }
    if (status == TITELLUS_OK) {
        status = run(d, job->count, draw_batch, job);
    }
    if (status == TITELLUS_OK && job->groups != NULL && !job->failed) {
        status = put_pieces(job, last_groups);
    }
    for (uint32_t i = 0; job->groups != NULL && i < last_groups; ++i) {
        tit_direct_close_group(&job->groups[i]);
    }
    tit_guard_free(guard, job->groups);
    tit_guard_free(guard, job->pieces);
    return status;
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
        below.usable = below.usable && d->frames[d->count - 1U].lanes == NULL;
    }
    if (status == TITELLUS_OK && direct.usable && below.usable) {
        direct_job job = {
            .drawing = d,
            .needs = needs,
            .direct = &direct,
            .base = base,
            .below = (base != TIT_NO_FRAME) ? &below : NULL,
        };
        status = draw_batches(&job);
        tit_guard_free(d->context.guard, job.batches);
        *done = !job.failed;
    }
    tit_direct_close(&direct);
    tit_direct_close(&below);
    return status;
}

titellus_status tit_draw(tit_drawing *drawing, const tit_output *output) {
    tit_guard *guard = drawing->context.guard;
    need *needs = tit_guard_calloc(guard, drawing->count, sizeof *needs);
    if (needs == NULL) {
        return tit_guard_status(guard);
    }
    titellus_status status = open_frames(drawing, output->area);
    if (status == TITELLUS_OK) {
        status = plan(drawing, output->area, needs);
    }
    bool done = false;
    if (status == TITELLUS_OK) {
        status = draw_shortly(drawing, needs, output, &done);
    }
    if (status == TITELLUS_OK && !done) {
        const uint64_t threads = 1U + (uint64_t)output->area.width * output->area.height / PIXELS_PER_THREAD;
        status = start_threads(drawing, (threads > drawing->threads) ? drawing->threads : (uint32_t)threads);
    }
    for (uint32_t i = 0; i < drawing->count && status == TITELLUS_OK && !done; ++i) {
        if (needs[i].used) {
            status = draw_frame(drawing, i, needs, output);
        }
    }
    for (uint32_t i = 0; i < drawing->count; ++i) {
        tit_guard_free(guard, needs[i].groups);
        tit_guard_free(guard, needs[i].list);
        if (status != TITELLUS_OK) { /* what was left half done is of no use to the next part */
            tit_frame_reset(guard, &drawing->frames[i], tit_plane_count(&drawing->context.kinds));
        }
    }
    tit_guard_free(guard, needs);
    return status;
}
