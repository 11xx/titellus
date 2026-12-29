#include "read_parts.h"

/* The slot that all planes of a frame are blended with in this way, or TIT_SLOTS when they differ. */
static uint32_t slot_below(const tit_drawing *d, const tit_frame_header *f, uint8_t mode) {
    for (uint32_t i = 0; f->blends != NULL && i <= d->picture.extras; ++i) {
        if (f->blends[i].mode != mode || f->blends[i].source != f->blends[0].source) {
            return TIT_SLOTS;
        }
    }
    return (f->blends != NULL) ? f->blends[0].source : TIT_SLOTS;
}

static bool is_as_wide(const tit_drawing *d, const tit_frame_header *f) {
    return f->type == TIT_FRAME_REGULAR && !f->covers && f->left <= 0 &&
           (int64_t)f->left + f->width >= d->picture.width && f->top >= 0;
}

/* What shows some rows of the picture whatever lies elsewhere: a frame that may be added to one of the same place. */
typedef struct strip {
    uint32_t top;
    uint32_t bottom;
    tit_frame_header *base; /* or null */
    int32_t below; /* the frame that shows the other rows, or TIT_NO_FRAME */
} strip;

static bool find_strip(tit_drawing *d, uint32_t index, strip *s) {
    tit_read_frame *frame = &d->frames[index];
    const tit_frame_header *f = &frame->header;
    if (!is_as_wide(d, f)) {
        return false;
    }
    *s = (strip){.top = (uint32_t)f->top, .bottom = (uint32_t)f->top + f->height, .below = TIT_NO_FRAME};
    uint32_t slot = slot_below(d, f, TIT_BLEND_REPLACE);
    if (slot == TIT_SLOTS) {
        const uint32_t base_slot = slot_below(d, f, TIT_BLEND_ADD);
        const int32_t base = (base_slot < TIT_SLOTS) ? frame->slots[base_slot] : TIT_NO_FRAME;
        if (base == TIT_NO_FRAME) {
            return false;
        }
        frame = &d->frames[base];
        tit_frame_header *b = &frame->header;
        slot = slot_below(d, b, TIT_BLEND_REPLACE);
        if (slot == TIT_SLOTS || !is_as_wide(d, b) || b->left != f->left || b->top != f->top || b->width != f->width ||
            b->height != f->height) {
            return false;
        }
        s->base = b;
    }
    s->below = frame->slots[slot];
    return s->below < (int32_t)index;
}

/* The rows of what is drawn from the first one to before the last. */
static tit_output rows_of(const tit_output *output, uint32_t first, uint32_t last) {
    tit_output rows = *output;
    rows.origin += (ptrdiff_t)(first - output->area.top) * output->step_y;
    rows.area.top = first;
    rows.area.height = last - first;
    return rows;
}

/* Draws rows as they are behind a frame, which covers all that is looked at when it is the only one that matters. */
static titellus_status draw_up_to(tit_drawing *d, uint32_t index, const strip *s, const tit_output *output) {
    tit_frame_header *f = &d->frames[index].header;
    const uint32_t count = d->count;
    const bool covers = f->covers;
    d->count = index + 1U;
    f->covers = covers || s != NULL;
    if (s != NULL && s->base != NULL) {
        s->base->covers = true;
    }
    const titellus_status status = tit_draw(d, output);
    if (s != NULL && s->base != NULL) {
        s->base->covers = false;
    }
    f->covers = covers;
    d->count = count;
    return status;
}

titellus_status tit_draw_parts(tit_drawing *d, const tit_output *output) {
    const uint32_t top = output->area.top;
    uint32_t bottom = top + output->area.height; /* of what is still to be drawn */
    uint32_t index = d->count - 1U;
    strip s;
    while (find_strip(d, index, &s) && s.below != TIT_NO_FRAME && s.bottom >= bottom) {
        if (s.top < bottom) {
            const uint32_t first = (s.top > top) ? s.top : top;
            const tit_output rows = rows_of(output, first, bottom);
            /* Drawing looks at every frame before this one. */
            const titellus_status status = tit_guard_spend(d->context.guard, index)
                                               ? draw_up_to(d, index, &s, &rows)
                                               : tit_guard_status(d->context.guard);
            if (status != TITELLUS_OK || first == top) {
                return status;
            }
            bottom = first;
        }
        index = (uint32_t)s.below;
    }
    const bool is_whole = find_strip(d, index, &s) && s.top <= top && s.bottom >= bottom;
    const tit_output rows = rows_of(output, top, bottom);
    return draw_up_to(d, index, is_whole ? &s : NULL, &rows);
}
