#include "play_canvas.h"

#include <stdatomic.h>
#include <string.h>

#include "layout.h"

enum {
    DRAWN = TIT_SLOTS, /* the frame that is drawn, among the frames of the stage */
    HEAP_PIXELS = 1 << 18, /* so many that memory by the page is worth it */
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
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        empty_slot(s, i);
    }
    s->shown = TIT_NO_CANVAS;
    s->drawn = TIT_NO_CANVAS;
}

void tit_stage_close(tit_stage *s) {
    tit_heap_worker *former = tit_heap_enter(s->drawing.heap, 0U);
    tit_stage_clear(s);
    for (uint32_t i = 0; i < TIT_CANVASES; ++i) {
        tit_guard_free(guard_of(s), s->canvases[i].pixels);
    }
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

/* Where to draw. A canvas that the frame lies on is drawn on itself unless it is needed as it is. */
static titellus_status choose_canvas(tit_stage *s, const tit_frame_header *f, uint32_t slot, bool is_cut_from,
                                     int32_t *chosen) {
    const size_t size = stride_of(s) * s->drawing.picture.height;
    const int32_t below = (f->covers || s->slots[f->blends[0].source].kind != TIT_SLOT_CANVAS)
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
    if (!f->covers && !tit_guard_spend(guard_of(s), (uint64_t)s->drawing.picture.width * s->drawing.picture.height)) {
        return tit_guard_status(guard_of(s));
    }
    if (below != TIT_NO_CANVAS) {
        memcpy(c->pixels, s->canvases[below].pixels, size);
        c->follows = s->canvases[below].follows;
        c->changed = s->canvases[below].changed;
    } else if (!f->covers) { /* an empty slot is black, and clear if there is an alpha */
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
    if (copies->first == copies->end) {
        return TITELLUS_OK;
    }
    p->count = copies->first;
    uint32_t used = 0;
    uint32_t start = 0;
    for (uint32_t g = 0; g < tit_frame_groups(&frame->header); ++g) {
        const uint32_t end = p->first[g + 1U];
        for (uint32_t i = start; i < end; ++i) {
            if (p->touching[i] < copies->first) {
                p->touching[used++] = p->touching[i];
            }
        }
        p->first[g + 1U] = used;
        start = end;
    }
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

/* Reads the part of a frame in front of its groups. */
static titellus_status open_frame(tit_stage *s, copy_range *copies) {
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
    titellus_status status = tit_frame_open(&s->drawing.context, headers, frame);
    status = (status == TITELLUS_OK) ? take_copies(s, frame, copies) : status;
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

/* All blends have to replace what is below, and to lie on the same frame. */
static bool is_plain(const tit_stage *s, const tit_frame_header *f) {
    for (uint32_t i = 0; f->blends != NULL && i <= s->drawing.context.kinds.extras; ++i) {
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
    if (!place->covers) {
        const tit_slot *below = &s->slots[place->blends[0].source];
        if ((below->kind == TIT_SLOT_CANVAS && below->is_early) || below->kind == TIT_SLOT_SHEET ||
            (below->kind == TIT_SLOT_EMPTY && s->is_partial)) {
            return TITELLUS_DAMAGED;
        }
    }
    copy_range copies = {0};
    int32_t canvas = TIT_NO_CANVAS;
    titellus_status status = open_frame(s, &copies);
    status = (status == TITELLUS_OK) ? choose_canvas(s, place, slot, copies.first < copies.end, &canvas) : status;
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!tit_area_is_empty(visible)) {
        const uint32_t x = (uint32_t)((int64_t)visible.left + place->left);
        const uint32_t y = (uint32_t)((int64_t)visible.top + place->top);
        status = draw_frame(s, visible, pixel_at(s, canvas, x, y));
        if (status == TITELLUS_TOO_LARGE && s->drawing.pool != NULL && atomic_load(&guard_of(s)->is_short)) {
            /* How much several threads need at once is up to chance. One doing the same needs the least. */
            tit_drawing_stop_threads(&s->drawing);
            tit_guard_start(guard_of(s), (uint64_t)atomic_load(&guard_of(s)->work));
            status = open_frame(s, &copies);
            status = (status == TITELLUS_OK) ? draw_frame(s, visible, pixel_at(s, canvas, x, y)) : status;
        }
        if (status == TITELLUS_OK) {
            status = put_copies(s, &s->frames[DRAWN], copies, visible, place, canvas);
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
