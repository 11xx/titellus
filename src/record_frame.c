#include "record_frame.h"

#include <stdlib.h>
#include <string.h>

#include "read_container.h"
#include "read_header.h"
#include "read_patches.h"
#include "record_list.h"

enum {
    MOST_FRAMES = TIT_SLOTS + 1,
};

/* The still picture as it is taken apart. */
typedef struct still {
    tit_guard guard;
    tit_codestream stream;
    tit_picture_header picture;
    tit_frame_header frames[MOST_FRAMES]; /* sheets, and the picture behind them */
    uint32_t count;
    uint32_t slots[TIT_SLOTS]; /* the new slot of each sheet by its old one */
    tit_patches patches;
    tit_in rest; /* what stands behind the patches in the first section of the picture */
} still;

static const tit_u32 section_field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};

static titellus_status open_still(still *s, const uint8_t *file, size_t size) {
    titellus_status status = tit_codestream_open(&s->guard, file, size, &s->stream);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_in in = tit_in_open(s->stream.data, s->stream.size);
    status = tit_picture_header_read(&in, &s->picture);
    uint64_t at = (uint64_t)(tit_in_place(&in) - s->stream.data);
    while (status == TITELLUS_OK && (s->count == 0U || !s->frames[s->count - 1U].is_last)) {
        if (s->count == MOST_FRAMES) {
            return TITELLUS_UNSUPPORTED;
        }
        status = tit_frame_header_read(&s->guard, &s->picture, s->stream.data, s->stream.size, &at, false,
                                       &s->frames[s->count]);
        s->count += (status == TITELLUS_OK) ? 1U : 0U;
    }
    return status;
}

static void close_still(still *s) {
    tit_patches_close(&s->guard, &s->patches);
    for (uint32_t i = 0; i < s->count; ++i) {
        tit_frame_header_close(&s->guard, &s->frames[i]);
    }
    tit_codestream_close(&s->guard, &s->stream);
}

static tit_section section_of(const still *s, const tit_frame_header *f, uint32_t section) {
    return (tit_section){s->stream.data + f->sections[section].at, f->sections[section].size};
}

static titellus_status read_patches(still *s) {
    const tit_frame_header *slots[TIT_SLOTS] = {NULL};
    const tit_frame_header *last = &s->frames[s->count - 1U];
    for (uint32_t i = 0; i + 1U < s->count; ++i) {
        slots[s->frames[i].slot] = &s->frames[i];
    }
    const tit_section first = section_of(s, last, 0U);
    s->rest = tit_in_open(first.data, first.size);
    return last->has_patches ? tit_patches_read(&s->guard, &s->rest, last, slots, 0U, &s->patches) : TITELLUS_OK;
}

/* By the box that is cut out, and then by the place from top to bottom. */
static int compare_moves(const void *a, const void *b) {
    const tit_move *m = a;
    const tit_move *n = b;
    const uint32_t x[6] = {m->from_y, m->from_x, m->width, m->height, m->y, m->x};
    const uint32_t y[6] = {n->from_y, n->from_x, n->width, n->height, n->y, n->x};
    for (uint32_t i = 0; i < 6U; ++i) {
        if (x[i] != y[i]) {
            return (x[i] < y[i]) ? -1 : 1;
        }
    }
    return 0;
}

/* Adds the moves, those of the same box together. Returns how many boxes there are then. */
static uint32_t add_moves(const tit_reframing *how, tit_listed_box *boxes, uint32_t box_count, tit_listed_place *places,
                          uint32_t place_count) {
    const uint32_t left = how->showing.is_placed ? how->showing.left : 0U;
    const uint32_t top = how->showing.is_placed ? how->showing.top : 0U;
    qsort(how->moves->items, how->moves->count, sizeof *how->moves->items, compare_moves);
    for (uint32_t i = 0; i < how->moves->count; ++i) {
        const tit_move *m = &how->moves->items[i];
        const tit_move *last = (i > 0U) ? m - 1 : NULL;
        places[place_count + i] = (tit_listed_place){.x = m->x - left, .y = m->y - top};
        if (last != NULL && last->from_x == m->from_x && last->from_y == m->from_y && last->width == m->width &&
            last->height == m->height) {
            boxes[box_count - 1U].count += 1U;
            continue;
        }
        boxes[box_count++] = (tit_listed_box){
            .slot = how->moves_slot,
            .x = m->from_x,
            .y = m->from_y,
            .width = m->width,
            .height = m->height,
            .first = place_count + i,
            .count = 1U,
            .replaces = true,
        };
    }
    return box_count;
}

/* Lists the patches that there are, with new slots, and then the moves. */
static bool put_list(const still *s, const tit_reframing *how, tit_bits *out) {
    const uint32_t moved = (how->moves != NULL) ? how->moves->count : 0U;
    const tit_patches *p = &s->patches;
    tit_listed_box *boxes = malloc(((size_t)p->source_count + moved + 1U) * sizeof *boxes);
    tit_listed_place *places = malloc(((size_t)p->count + moved + 1U) * sizeof *places);
    const tit_frame_header *last = &s->frames[s->count - 1U];
    bool ok = boxes != NULL && places != NULL;
    uint32_t used = 0;
    for (uint32_t i = 0; ok && i < p->source_count; ++i) {
        const tit_patch_source *from = &p->sources[i];
        boxes[i] = (tit_listed_box){
            .slot = s->slots[from->slot],
            .x = from->left,
            .y = from->top,
            .width = from->width,
            .height = from->height,
            .first = used,
        };
        for (; used < p->count && p->items[used].source == i; ++used) {
            places[used] = (tit_listed_place){.x = p->items[used].left, .y = p->items[used].top};
            boxes[i].count += 1U;
        }
    }
    uint32_t count = p->source_count;
    if (ok && moved > 0U) {
        count = add_moves(how, boxes, count, places, p->count);
    }
    if (ok && how->has_middle) {
        boxes[count++] = (tit_listed_box){.slot = how->middle_slot,
                                          .width = last->width,
                                          .height = last->height,
                                          .first = p->count + moved,
                                          .count = 1U};
        places[p->count + moved] = (tit_listed_place){0U, 0U};
    }
    ok = ok && tit_put_listed(out, boxes, count, places);
    free(boxes);
    free(places);
    return ok;
}

/* Appends the rest of a section, which may begin within a byte. */
static bool put_rest(tit_bits *out, tit_in in) {
    if (!tit_bits_reserve(out, (size_t)(in.end - in.at) + 2U * TIT_BITS_SLACK)) {
        return false;
    }
    const uint32_t odd = in.count % 8U;
    tit_put(out, tit_in_take(&in, odd), odd);
    const uint8_t *from = tit_in_place(&in);
    const tit_bits rest = {.data = (uint8_t *)(uintptr_t)from, .len = (size_t)(in.end - from)};
    return tit_put_bits(out, &rest);
}

/* Appends the table of sections and the sections; the first one is given where it differs from what is there. */
static bool put_body(tit_bits *out, const still *s, const tit_frame_header *f, const tit_bits *first) {
    size_t size = 0;
    for (uint32_t i = 0; i < f->section_count; ++i) {
        size += f->sections[i].size;
    }
    size += (first != NULL) ? first->len : 0U;
    if (!tit_bits_reserve(out, size + (size_t)f->section_count * 4U + TIT_BITS_SLACK)) {
        return false;
    }
    for (uint32_t i = 0; i < f->section_count; ++i) {
        tit_put_u32(out, &section_field, (i == 0U && first != NULL) ? (uint32_t)first->len : f->sections[i].size);
    }
    tit_align(out);
    for (uint32_t i = 0; i < f->section_count; ++i) {
        const bool is_new = i == 0U && first != NULL;
        const tit_section part = is_new ? (tit_section){first->data, first->len} : section_of(s, f, i);
        if (part.size > 0U) {
            memcpy(out->data + out->len, part.data, part.size);
            out->len += part.size;
        }
    }
    return true;
}

static bool put_fields(tit_bits *out, const tit_frame *frame) {
    if (!tit_put_frame_fields(out, frame) || !tit_bits_reserve(out, TIT_BITS_SLACK)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* sections in their natural order */
    tit_align(out);
    return true;
}

static bool put_sheet(tit_bits *out, const still *s, const tit_frame_header *f) {
    const tit_frame frame = {
        .kind = TIT_FRAME_SHEET,
        .width = f->width,
        .height = f->height,
        .group_dim = f->group_dim,
        .slot = s->slots[f->slot],
    };
    return put_fields(out, &frame) && put_body(out, s, f, NULL);
}

/* Gives each sheet one of the free slots, its own if that is one. False if they are too few. */
static bool choose_slots(still *s, uint32_t free_slots, uint32_t *slots_taken) {
    uint32_t taken = 0;
    for (uint32_t i = 0; i + 1U < s->count; ++i) {
        const uint32_t slot = s->frames[i].slot;
        if (slot < free_slots) {
            s->slots[slot] = slot;
            taken |= 1U << slot;
        }
    }
    for (uint32_t i = 0; i + 1U < s->count; ++i) {
        const uint32_t slot = s->frames[i].slot;
        if (slot >= free_slots) {
            const uint32_t next = (uint32_t)__builtin_ctz(~taken);
            if (next >= free_slots) {
                return false;
            }
            s->slots[slot] = next;
            taken |= 1U << next;
        }
    }
    *slots_taken = taken;
    return true;
}

/* Writes what the still picture has become, with patches in a list of their own where that is needed. */
static bool put_all(const still *s, const tit_reframing *how, tit_bits *sheets, tit_waiting_frame *waiting) {
    const tit_frame_header *last = &s->frames[s->count - 1U];
    const bool has_more = how->has_middle || (how->moves != NULL && how->moves->count > 0U);
    bool is_changed = has_more;
    bool ok = true;
    for (uint32_t i = 0; ok && i + 1U < s->count; ++i) {
        is_changed = is_changed || s->slots[s->frames[i].slot] != s->frames[i].slot;
        ok = put_sheet(sheets, s, &s->frames[i]);
    }
    tit_bits first = {0};
    if (ok && is_changed) {
        ok = put_list(s, how, &first) && put_rest(&first, s->rest);
        if (ok) {
            tit_align(&first);
        }
    }
    waiting->frame = (tit_frame){
        .kind = TIT_FRAME_PICTURE,
        .width = last->width,
        .height = last->height,
        .group_dim = last->group_dim,
        .has_patches = last->has_patches || has_more,
    };
    waiting->showing = how->showing;
    waiting->body.len = 0;
    ok = ok && put_body(&waiting->body, s, last, is_changed ? &first : NULL);
    tit_drop(first.data);
    return ok;
}

titellus_status tit_reframe(const uint8_t *file, size_t size, const tit_reframing *how, tit_bits *sheets,
                            tit_waiting_frame *waiting, bool *fits) {
    still *s = calloc(1, sizeof *s);
    if (s == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    tit_guard_init(&s->guard, SIZE_MAX / 2U, NULL);
    tit_guard_start(&s->guard, UINT64_MAX);
    titellus_status status = open_still(s, file, size);
    status = (status == TITELLUS_OK) ? read_patches(s) : status;
    if (status == TITELLUS_OK) {
        *fits = !s->picture.is_wide && choose_slots(s, how->sheet_slots, &waiting->taken);
        if (*fits && !put_all(s, how, sheets, waiting)) {
            status = TITELLUS_NO_MEMORY;
        }
    }
    close_still(s);
    free(s);
    return status;
}

bool tit_put_waiting(tit_bits *out, const tit_waiting_frame *waiting) {
    tit_frame frame = waiting->frame;
    frame.showing = &waiting->showing;
    return put_fields(out, &frame) && tit_put_bits(out, &waiting->body);
}
