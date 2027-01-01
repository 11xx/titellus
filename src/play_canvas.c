#include "play_canvas.h"

#include <stdatomic.h>
#include <string.h>

#include "layout.h"

enum {
    DRAWN = TIT_SLOTS, /* the frame that is drawn, among the frames of the stage */
    HEAP_PIXELS = 1 << 18, /* so many that memory by the page is worth it */
    PATTERN = 192, /* bytes that whole pixels of three and of four bytes make up */
};

static tit_guard *guard_of(const tit_stage *s) {
    return s->drawing.context.guard;
}

static uint32_t planes_of(const tit_stage *s) {
    return tit_plane_count(&s->drawing.context.kinds);
}

static size_t stride_of(const tit_stage *s) {
    return (size_t)s->drawing.picture.width * tit_layout_bytes(s->layout);
}

static uint8_t *pixel_at(const tit_stage *s, int32_t canvas, uint32_t x, uint32_t y) {
    return s->canvases[canvas].pixels + y * stride_of(s) + (size_t)x * tit_layout_bytes(s->layout);
}

static void empty_slot(tit_stage *s, uint32_t slot) {
    if (s->slots[slot].kind == TIT_SLOT_SHEET) {
        tit_frame_close(guard_of(s), &s->frames[slot], planes_of(s));
    }
    s->slots[slot] = (tit_slot){.canvas = TIT_NO_CANVAS};
}

void tit_stage_clear(tit_stage *s) {
    tit_heap_worker *former = tit_heap_enter(s->drawing.heap, 0U);
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        empty_slot(s, i);
    }
    s->shown = TIT_NO_CANVAS;
    s->drawn = TIT_NO_CANVAS;
    for (uint32_t i = 0; s->drawing.is_tight && i < TIT_CANVASES; ++i) {
        tit_guard_free(guard_of(s), s->canvases[i].pixels);
        s->canvases[i].pixels = NULL;
    }
    if (s->drawing.is_tight) {
        tit_guard_free(guard_of(s), s->differences);
        s->differences = NULL;
    }
    tit_heap_leave(former);
}

void tit_stage_close(tit_stage *s) {
    tit_heap_worker *former = tit_heap_enter(s->drawing.heap, 0U);
    tit_stage_clear(s);
    for (uint32_t i = 0; i < TIT_CANVASES; ++i) {
        tit_guard_free(guard_of(s), s->canvases[i].pixels);
    }
    tit_guard_free(guard_of(s), s->differences);
    tit_pool_close(s->drawing.pool);
    tit_heap_leave(former);
    tit_heap_close(s->drawing.heap);
}

void tit_stage_forget_shown(tit_stage *s) {
    s->shown = TIT_NO_CANVAS;
    for (uint32_t i = 0; i < TIT_CANVASES; ++i) {
        s->canvases[i].follows = false;
    }
}

/* Whether a canvas is needed after a frame has been put in this slot, or TIT_SLOTS for none. */
static bool is_needed(const tit_stage *s, int32_t canvas, uint32_t slot) {
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        if (i != slot && s->slots[i].kind == TIT_SLOT_CANVAS && s->slots[i].canvas == canvas) {
            return true;
        }
    }
    return false;
}

static int32_t find_free(const tit_stage *s) {
    int32_t i = 0;
    while (i == s->shown || is_needed(s, i, TIT_SLOTS)) {
        i += 1;
    }
    return i;
}

/* Whether what is in a slot can be seen through the frame or around it. */
static bool lies_on_another(const tit_frame_header *f) {
    return !f->covers || (f->blends != NULL && f->blends[0].mode == TIT_BLEND_ADD);
}

/* Where to draw. A canvas that the frame lies on is drawn on itself unless it is needed as it is. */
static titellus_status choose_canvas(tit_stage *s, const tit_frame_header *f, uint32_t slot, bool is_cut_from,
                                     int32_t *chosen) {
    const bool lies = lies_on_another(f);
    const size_t size = stride_of(s) * s->drawing.picture.height;
    const int32_t below = (!lies || s->slots[f->blends[0].source].kind != TIT_SLOT_CANVAS)
                              ? TIT_NO_CANVAS
                              : s->slots[f->blends[0].source].canvas;
    if (below != TIT_NO_CANVAS && !is_cut_from && !is_needed(s, below, slot)) {
        *chosen = below;
        return TITELLUS_OK;
    }
    const int32_t canvas = find_free(s);
    tit_canvas *c = &s->canvases[canvas];
    if (c->pixels == NULL) {
        c->pixels = tit_guard_alloc(guard_of(s), size, 1U);
        if (c->pixels == NULL) {
            return tit_guard_status(guard_of(s));
        }
    }
    c->follows = false;
    if (lies && !tit_guard_spend(guard_of(s), (uint64_t)s->drawing.picture.width * s->drawing.picture.height)) {
        return tit_guard_status(guard_of(s));
    }
    if (below != TIT_NO_CANVAS) {
        memcpy(c->pixels, s->canvases[below].pixels, size);
        c->follows = s->canvases[below].follows;
        c->changed = s->canvases[below].changed;
    } else if (lies) { /* an empty slot is black, and clear if there is an alpha */
        const uint32_t bytes = tit_layout_bytes(s->layout);
        const uint8_t last = (tit_layout_has_alpha(s->layout) && s->drawing.picture.alpha != TIT_NO_ALPHA) ? 0U : 255U;
        memset(c->pixels, 0, size);
        for (size_t i = 3; bytes == 4U && last != 0U && i < size; i += bytes) {
            c->pixels[i] = last;
        }
    }
    *chosen = canvas;
    return TITELLUS_OK;
}

/* The patches that are cut from canvases, which come last. */
typedef struct copy_range {
    uint32_t first;
    uint32_t end;
} copy_range;

/* Leaves only so many of the patches of a frame, the first ones. */
static void cut_patches(tit_read_frame *frame, uint32_t count) {
    tit_patches *p = &frame->patches;
    uint32_t used = 0;
    uint32_t start = 0;
    for (uint32_t g = 0; g < tit_frame_groups(&frame->header); ++g) {
        const uint32_t end = p->first[g + 1U];
        for (uint32_t i = start; i < end; ++i) {
            if (p->touching[i] < count) {
                p->touching[used++] = p->touching[i];
            }
        }
        p->first[g + 1U] = used;
        start = end;
    }
    p->count = count;
}

/* Takes these out of the lists that the drawing gets, since they are copied when it is done. */
static titellus_status take_copies(const tit_stage *s, tit_read_frame *frame, copy_range *copies) {
    tit_patches *p = &frame->patches;
    const tit_plane_kinds *k = &s->drawing.context.kinds;
    *copies = (copy_range){p->count, p->count};
    for (uint32_t i = 0; i < p->count; ++i) {
        const bool is_copy = s->slots[p->sources[p->items[i].source].slot].kind == TIT_SLOT_CANVAS;
        for (uint32_t b = 0; is_copy && b <= k->extras; ++b) {
            if (p->blends[p->items[i].blends + b].mode != TIT_BLEND_REPLACE) {
                return TITELLUS_UNSUPPORTED;
            }
        }
        if (!is_copy && copies->first < i) {
            return TITELLUS_UNSUPPORTED; /* it lies on what is not there yet when it is drawn */
        }
        copies->first = (is_copy && copies->first > i) ? i : copies->first;
    }
    if (copies->first < copies->end) {
        cut_patches(frame, copies->first);
    }
    return TITELLUS_OK;
}

/* Whether all samples of some planes are the same as the first one, or as the value if there is one already. */
static bool are_flat(const tit_plane *planes, uint32_t count, bool has_value, int32_t *value) {
    *value = has_value ? *value : planes[0].data[0];
    int32_t odd = 0;
    for (uint32_t i = 0; odd == 0 && i < count; ++i) {
        for (uint32_t y = 0; odd == 0 && y < planes[i].height; ++y) {
            const int32_t *row = planes[i].data + (size_t)y * planes[i].stride;
            for (uint32_t x = 0; x < planes[i].width; ++x) {
                odd |= row[x] ^ *value;
            }
        }
    }
    return odd == 0;
}

/* Finds out whether all samples of a sheet are the same. */
static titellus_status sort_sheet(tit_stage *s, uint32_t slot) {
    const tit_frame_header *none[TIT_SLOTS] = {NULL};
    const tit_frame_context *c = &s->drawing.context;
    tit_read_frame *sheet = &s->frames[slot];
    titellus_status status = sheet->opened ? TITELLUS_OK : tit_frame_open(c, none, false, sheet);
    if (status == TITELLUS_OK && !sheet->local && !sheet->complete && sheet->here == sheet->shared.count) {
        status = tit_frame_complete(c, sheet);
    }
    bool is_flat = status == TITELLUS_OK && (sheet->local || sheet->complete);
    int32_t value = 0;
    if (is_flat && sheet->complete) {
        is_flat = are_flat(sheet->shared.planes, planes_of(s), false, &value);
    }
    for (uint32_t g = 0; is_flat && !sheet->complete && g < tit_frame_groups(&sheet->header); ++g) {
        tit_modular samples = {0};
        status = tit_frame_read_group(c, sheet, g, &samples);
        is_flat = status == TITELLUS_OK && are_flat(samples.planes, planes_of(s), g > 0U, &value);
        tit_modular_close(guard_of(s), &samples);
    }
    s->slots[slot].is_sorted = status == TITELLUS_OK;
    s->slots[slot].is_flat = is_flat;
    s->slots[slot].flat_value = value;
    return status;
}

/*
 * Takes the last patch of a frame that is added out of the lists. It has to add the same to all samples, which brings
 * differences below zero into the range of what a drawing gives out. Without it they might be cut off there unseen.
 */
static titellus_status take_middle(tit_stage *s, tit_read_frame *frame, int32_t *value) {
    const tit_patches *p = &frame->patches;
    if (p->count == 0U) {
        return TITELLUS_UNSUPPORTED;
    }
    const tit_patch *last = &p->items[p->count - 1U];
    const tit_patch_source *from = &p->sources[last->source];
    if (last->left != 0U || last->top != 0U || from->width != frame->header.width ||
        from->height != frame->header.height || p->blends[last->blends].mode != TIT_BLEND_ADD) {
        return TITELLUS_UNSUPPORTED;
    }
    const tit_slot *slot = &s->slots[from->slot];
    const titellus_status status = slot->is_sorted ? TITELLUS_OK : sort_sheet(s, from->slot);
    if (status != TITELLUS_OK || !slot->is_flat) {
        return (status != TITELLUS_OK) ? status : TITELLUS_UNSUPPORTED;
    }
    *value = slot->flat_value;
    cut_patches(frame, p->count - 1U);
    return TITELLUS_OK;
}

/* Copies what lies on the visible part of the frame, whose place on the picture is where. */
static titellus_status put_copies(const tit_stage *s, const tit_read_frame *frame, copy_range copies, tit_area visible,
                                  const tit_frame_header *place, int32_t canvas) {
    const tit_patches *p = &frame->patches;
    const size_t bytes = tit_layout_bytes(s->layout);
    for (uint32_t i = copies.first; i < copies.end; ++i) {
        const tit_patch *patch = &p->items[i];
        const tit_patch_source *from = &p->sources[patch->source];
        const tit_area all = {.left = patch->left, .top = patch->top, .width = from->width, .height = from->height};
        const tit_area a = tit_area_meet(all, visible);
        if (tit_area_is_empty(a)) {
            continue;
        }
        if (!tit_guard_spend(guard_of(s), (uint64_t)a.width * a.height)) {
            return tit_guard_status(guard_of(s));
        }
        const int32_t source = s->slots[from->slot].canvas;
        const uint32_t x = (uint32_t)((int64_t)a.left + place->left);
        const uint32_t y = (uint32_t)((int64_t)a.top + place->top);
        for (uint32_t row = 0; row < a.height; ++row) {
            memcpy(pixel_at(s, canvas, x, y + row),
                   pixel_at(s, source, from->left + a.left - all.left, from->top + a.top - all.top + row),
                   a.width * bytes);
        }
    }
    return TITELLUS_OK;
}

/* What becomes of a frame beside its own pixels. */
typedef struct frame_extras {
    copy_range copies;
    int32_t middle; /* for a frame that is added: what is added to all of its samples */
} frame_extras;

/* Reads the part of a frame in front of its groups. */
static titellus_status open_frame(tit_stage *s, bool is_added, frame_extras *more) {
    tit_read_frame *frame = &s->frames[DRAWN];
    const tit_frame_header early = {
        .keeps_itself = true,
        .width = s->drawing.picture.width,
        .height = s->drawing.picture.height,
    };
    const tit_frame_header late = {.width = early.width, .height = early.height};
    const tit_frame_header *headers[TIT_SLOTS] = {NULL};
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        const tit_slot *slot = &s->slots[i];
        frame->slots[i] = (slot->kind == TIT_SLOT_SHEET) ? (int32_t)i : TIT_NO_FRAME;
        headers[i] = (slot->kind == TIT_SLOT_SHEET)    ? &s->frames[i].header
                     : (slot->kind == TIT_SLOT_CANVAS) ? (slot->is_early ? &early : &late)
                                                       : NULL;
    }
    titellus_status status = tit_frame_open(&s->drawing.context, headers, false, frame);
    status = (status == TITELLUS_OK) ? take_copies(s, frame, &more->copies) : status;
    if (status == TITELLUS_OK && is_added) {
        status = (more->copies.first < more->copies.end) ? TITELLUS_UNSUPPORTED : take_middle(s, frame, &more->middle);
    }
    if (status == TITELLUS_OK && frame->patches.count == 0U) {
        frame->header.has_patches = false;
    }
    return status;
}

/* Draws what the frame itself holds, as if it were a picture of its own. */
static titellus_status draw_frame(tit_stage *s, tit_area visible, uint8_t *pixels) {
    tit_picture_header alone = s->drawing.picture;
    alone.width = s->frames[DRAWN].header.width;
    alone.height = s->frames[DRAWN].header.height;
    const titellus_rectangle part = {visible.left, visible.top, visible.width, visible.height};
    const tit_output output = tit_output_open(&alone, part, s->layout, pixels, stride_of(s));
    return tit_draw(&s->drawing, &output);
}

/* Adds some bytes, and to each what the pattern has at its place. False if a sum is no byte. */
static bool add_bytes(const uint8_t *from, const int16_t *pattern, uint8_t *to, size_t count) {
    int32_t odd = 0;
    for (size_t i = 0; i < count; ++i) {
        const int16_t sum = (int16_t)(to[i] + from[i] + pattern[i]);
        odd |= sum;
        to[i] = (uint8_t)sum;
    }
    return ((uint32_t)odd & ~255U) == 0U;
}

/* Adds what was drawn to the visible part of a canvas. */
static titellus_status put_sum(const tit_stage *s, int32_t middle, tit_area visible, const tit_frame_header *place,
                               int32_t canvas) {
    const size_t bytes = tit_layout_bytes(s->layout);
    const uint32_t x = (uint32_t)((int64_t)visible.left + place->left);
    const uint32_t y = (uint32_t)((int64_t)visible.top + place->top);
    int16_t pattern[PATTERN];
    if (middle < -UINT8_MAX || middle > UINT8_MAX) {
        return TITELLUS_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < PATTERN; ++i) {
        pattern[i] = (int16_t)((i % bytes == 3U) ? -UINT8_MAX : middle); /* the fourth byte of both is 255 */
    }
    bool fits = tit_guard_spend(guard_of(s), (uint64_t)visible.width * visible.height);
    for (uint32_t row = 0; fits && row < visible.height; ++row) {
        const uint8_t *from = s->differences + row * stride_of(s);
        uint8_t *to = pixel_at(s, canvas, x, y + row);
        const size_t size = visible.width * bytes;
        for (size_t i = 0; i < size; i += PATTERN) {
            fits = add_bytes(from + i, pattern, to + i, (size - i < PATTERN) ? size - i : PATTERN) && fits;
        }
    }
    const titellus_status status = tit_guard_status(guard_of(s));
    return (status != TITELLUS_OK) ? status : fits ? TITELLUS_OK : TITELLUS_UNSUPPORTED;
}

/* All blends have to replace what is below, and to lie on the same frame, or colours alone are added to it. */
static bool is_plain(const tit_stage *s, const tit_frame_header *f) {
    const bool is_added =
        f->blends != NULL && f->blends[0].mode == TIT_BLEND_ADD && s->drawing.context.kinds.extras == 0U;
    for (uint32_t i = 0; !is_added && f->blends != NULL && i <= s->drawing.context.kinds.extras; ++i) {
        if (f->blends[i].mode != TIT_BLEND_REPLACE || (!f->covers && f->blends[i].source != f->blends[0].source)) {
            return false;
        }
    }
    const bool is_whole =
        f->left == 0 && f->top == 0 && f->width == s->drawing.picture.width && f->height == s->drawing.picture.height;
    return f->supported && (is_whole || !f->keeps_itself);
}

/* The part of a frame that lies on the picture, counted from the corner of the frame. */
static tit_area visible_part(const tit_stage *s, const tit_frame_header *f) {
    const int64_t left = (f->left < 0) ? -(int64_t)f->left : 0;
    const int64_t top = (f->top < 0) ? -(int64_t)f->top : 0;
    int64_t right = (int64_t)s->drawing.picture.width - f->left;
    int64_t bottom = (int64_t)s->drawing.picture.height - f->top;
    right = (right > f->width) ? f->width : right;
    bottom = (bottom > f->height) ? f->height : bottom;
    if (right <= left || bottom <= top) {
        return (tit_area){0};
    }
    return (tit_area){(uint32_t)left, (uint32_t)top, (uint32_t)(right - left), (uint32_t)(bottom - top)};
}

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

/* Draws the frame, whose header is given with its place on the picture. */
static titellus_status put_picture(tit_stage *s, const tit_frame_header *place) {
    const uint32_t slot = place->is_kept ? place->slot : (uint32_t)TIT_SLOTS;
    const tit_area visible = visible_part(s, place);
    const bool is_added = place->blends != NULL && place->blends[0].mode == TIT_BLEND_ADD;
    if (lies_on_another(place)) {
        const tit_slot *below = &s->slots[place->blends[0].source];
        if ((below->kind == TIT_SLOT_CANVAS && below->is_early) || below->kind == TIT_SLOT_SHEET ||
            (below->kind == TIT_SLOT_EMPTY && s->is_partial)) {
            return TITELLUS_DAMAGED;
        }
    }
    if (is_added && s->differences == NULL) {
        s->differences = tit_guard_alloc(guard_of(s), stride_of(s) * s->drawing.picture.height, 1U);
        if (s->differences == NULL) {
            return tit_guard_status(guard_of(s));
        }
    }
    frame_extras more = {.middle = 0};
    int32_t canvas = TIT_NO_CANVAS;
    titellus_status status = open_frame(s, is_added, &more);
    const bool has_copies = more.copies.first < more.copies.end;
    status = (status == TITELLUS_OK) ? choose_canvas(s, place, slot, has_copies, &canvas) : status;
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!tit_area_is_empty(visible)) {
        const uint32_t x = (uint32_t)((int64_t)visible.left + place->left);
        const uint32_t y = (uint32_t)((int64_t)visible.top + place->top);
        uint8_t *onto = is_added ? s->differences : pixel_at(s, canvas, x, y);
        status = draw_frame(s, visible, onto);
        if (status == TITELLUS_TOO_LARGE && s->drawing.pool != NULL && atomic_load(&guard_of(s)->is_short)) {
            /* How much several threads need at once is up to chance. One doing the same needs the least. */
            tit_drawing_stop_threads(&s->drawing);
            tit_guard_start(guard_of(s), (uint64_t)atomic_load(&guard_of(s)->work));
            status = open_frame(s, is_added, &more);
            status = (status == TITELLUS_OK) ? draw_frame(s, visible, onto) : status;
        }
        if (status == TITELLUS_OK) {
            status = is_added ? put_sum(s, more.middle, visible, place, canvas)
                              : put_copies(s, &s->frames[DRAWN], more.copies, visible, place, canvas);
        }
        const tit_area on_picture = {.left = x, .top = y, .width = visible.width, .height = visible.height};
        s->canvases[canvas].changed = join_areas(s->canvases[canvas].changed, on_picture);
    }
    if (status == TITELLUS_OK) {
        s->drawn = canvas;
        if (place->is_kept) {
            empty_slot(s, slot);
            s->slots[slot] = (tit_slot){.kind = TIT_SLOT_CANVAS, .canvas = canvas, .is_early = place->keeps_itself};
        }
    }
    return status;
}

static titellus_status put_sheet(tit_stage *s, tit_frame_header *header) {
    const uint32_t slot = header->slot;
    if (!header->supported || header->has_patches) {
        return TITELLUS_UNSUPPORTED;
    }
    empty_slot(s, slot);
    s->frames[slot] = (tit_read_frame){.header = *header, .slots = {-1, -1, -1, -1}};
    s->slots[slot] = (tit_slot){.kind = TIT_SLOT_SHEET, .canvas = TIT_NO_CANVAS};
    *header = (tit_frame_header){0};
    return TITELLUS_OK;
}

titellus_status tit_stage_put(tit_stage *s, tit_frame_header *header) {
    if (header->type == TIT_FRAME_REFERENCE && header->keeps_itself) {
        return put_sheet(s, header);
    }
    if (!is_plain(s, header)) {
        return TITELLUS_UNSUPPORTED;
    }
    const tit_frame_header place = *header;
    tit_read_frame *frame = &s->frames[DRAWN];
    *frame = (tit_read_frame){.header = *header};
    frame->header.left = 0;
    frame->header.top = 0;
    frame->header.covers = true;
    frame->header.blends = NULL; /* blending is up to the canvases */
    frame->header.keeps_itself = false;
    s->drawing.frames = s->frames;
    s->drawing.count = DRAWN + 1U;
    if ((uint64_t)place.width * place.height >= HEAP_PIXELS && s->drawing.heap_size > 0U) {
        tit_drawing_open_heap(&s->drawing);
    }
    tit_heap_worker *former = tit_heap_enter(s->drawing.heap, 0U);
    const titellus_status status = put_picture(s, &place);
    tit_frame_close(guard_of(s), frame, planes_of(s));
    tit_heap_leave(former);
    tit_guard_free(guard_of(s), place.blends);
    *header = (tit_frame_header){0};
    return status;
}

/* The rows and columns that hold all pixels in which two canvases differ. */
static tit_area compare(const tit_stage *s, int32_t now, int32_t before) {
    const size_t stride = stride_of(s);
    const uint32_t bytes = tit_layout_bytes(s->layout);
    const uint32_t height = s->drawing.picture.height;
    size_t left = stride;
    size_t right = 0;
    uint32_t top = height;
    uint32_t bottom = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *a = pixel_at(s, now, 0U, y);
        const uint8_t *b = pixel_at(s, before, 0U, y);
        if (memcmp(a, b, stride) == 0) {
            continue;
        }
        top = (y < top) ? y : top;
        bottom = y + 1U;
        size_t x = 0;
        while (x < left && a[x] == b[x]) {
            x += 1U;
        }
        left = x;
        x = stride;
        while (x > right && a[x - 1U] == b[x - 1U]) {
            x -= 1U;
        }
        right = x;
    }
    if (bottom == 0U) {
        return (tit_area){0};
    }
    const uint32_t first = (uint32_t)(left / bytes);
    return (tit_area){
        .left = first, .top = top, .width = (uint32_t)((right + bytes - 1U) / bytes) - first, .height = bottom - top};
}

titellus_status tit_stage_show(tit_stage *s, uint8_t *pixels, size_t stride, tit_area *changed) {
    const size_t bytes = tit_layout_bytes(s->layout);
    const tit_canvas *drawn = &s->canvases[s->drawn];
    tit_area area = {.width = s->drawing.picture.width, .height = s->drawing.picture.height};
    if (s->shown != TIT_NO_CANVAS) {
        const tit_canvas *shown = &s->canvases[s->shown];
        area = drawn->follows ? drawn->changed : join_areas(compare(s, s->drawn, s->shown), shown->changed);
    }
    for (uint32_t y = 0; y < area.height; ++y) {
        memcpy(pixels + (area.top + y) * stride + area.left * bytes, pixel_at(s, s->drawn, area.left, area.top + y),
               area.width * bytes);
    }
    tit_stage_forget_shown(s);
    s->shown = s->drawn;
    s->canvases[s->shown].follows = true;
    s->canvases[s->shown].changed = (tit_area){0};
    *changed = area;
    return TITELLUS_OK;
}
