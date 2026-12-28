#include "read_ground.h"

enum {
    STORE_BYTES = 1 << 15,
    FIRST_CHANGES = 128,
};

typedef struct tit_ground_store {
    struct tit_ground_store *next;
    size_t used;
    uint8_t bytes[];
} tit_ground_store;

/* What is needed while rows come in. */
typedef struct ground_reader {
    const tit_direct *direct;
    tit_ground *ground;
    uint32_t top; /* of the group */
    uint32_t left; /* of the part on the group */
    const uint32_t *tops;
    uint32_t top_count; /* that lie ahead */
    uint8_t *pixels; /* of the last row */
    uint32_t from; /* the columns in which these are out of date, up to but without to */
    uint32_t to;
    bool fits;
} ground_reader;

static uint8_t *find_room(tit_guard *guard, tit_ground *g, size_t bytes) {
    tit_ground_store *s = g->stores;
    if (s == NULL || STORE_BYTES - s->used < bytes) {
        s = tit_guard_alloc(guard, 1U, sizeof *s + STORE_BYTES);
        if (s == NULL) {
            return NULL;
        }
        s->next = g->stores;
        s->used = 0U;
        g->stores = s;
    }
    uint8_t *room = s->bytes + s->used;
    s->used += bytes;
    return room;
}

/* Notes these columns of the last row. A failure is noted by the guard. */
static void note_change(ground_reader *r, uint32_t y, uint32_t from, uint32_t to) {
    tit_guard *guard = r->direct->context->guard;
    tit_ground *g = r->ground;
    const uint32_t step = (uint32_t)r->direct->output->step_x;
    if (g->count == g->capacity) {
        const uint32_t capacity = g->capacity * 2U + FIRST_CHANGES;
        tit_ground_change *changes = tit_guard_grow(guard, g->changes, capacity, sizeof *changes);
        if (changes == NULL) {
            return;
        }
        g->changes = changes;
        g->capacity = capacity;
    }
    const tit_ground_change c = {.y = y, .from = from * step, .bytes = (to - from) * step};
    uint8_t *room = find_room(guard, g, c.bytes);
    if (room != NULL) {
        memcpy(room, r->pixels + c.from, c.bytes);
        g->changes[g->count] = c;
        g->changes[g->count++].pixels = room;
    }
}

static void take_row(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to) {
    ground_reader *r = context;
    const tit_area part = r->ground->part;
    const uint32_t on_frame = r->top + y;
    from = (from > r->left) ? from - r->left : 0U;
    to = (to > r->left) ? to - r->left : 0U;
    to = (to < part.width) ? to : part.width;
    r->from = (from < r->from) ? from : r->from;
    r->to = (to > r->to) ? to : r->to;
    if (!r->fits || on_frame < part.top || on_frame >= part.top + part.height) {
        return;
    }
    const uint32_t first = r->from;
    const uint32_t behind = r->to;
    if (first < behind) {
        r->fits = tit_direct_put_colours(r->direct, row + r->left + first, behind - first,
                                         r->pixels + (size_t)first * (size_t)r->direct->output->step_x);
        r->from = part.width;
        r->to = 0U;
    }
    if (r->top_count > 0U && r->tops[0] == on_frame) {
        r->tops += 1U;
        r->top_count -= 1U;
        note_change(r, on_frame, 0U, part.width);
    } else if (first < behind) {
        note_change(r, on_frame, first, behind);
    }
}

titellus_status tit_ground_read(const tit_direct *direct, uint32_t group, tit_area part, const uint32_t *tops,
                                uint32_t top_count, tit_ground *ground, bool *fits) {
    tit_guard *guard = direct->context->guard;
    const tit_area whole = tit_area_of_group(&direct->frame->header, group);
    *ground = (tit_ground){.part = part};
    *fits = false;
    ground_reader r = {
        .direct = direct,
        .ground = ground,
        .top = whole.top,
        .left = part.left - whole.left,
        .tops = tops,
        .top_count = top_count,
        .pixels = tit_guard_alloc(guard, part.width, (size_t)direct->output->step_x),
        .from = part.width,
        .fits = true,
    };
    if (r.pixels == NULL) {
        return tit_guard_status(guard);
    }
    while (r.top_count > 0U && r.tops[0] < part.top) {
        r.tops += 1U;
        r.top_count -= 1U;
    }
    const tit_row_sink sink = {.take = take_row, .context = &r};
    titellus_status status = tit_frame_read_indices(direct->context, direct->frame, group, &sink);
    status = (status == TITELLUS_OK) ? tit_guard_status(guard) : status;
    *fits = status == TITELLUS_OK && r.fits;
    tit_guard_free(guard, r.pixels);
    return status;
}

void tit_ground_close(tit_guard *guard, tit_ground *ground) {
    while (ground->stores != NULL) {
        tit_ground_store *next = ground->stores->next;
        tit_guard_free(guard, ground->stores);
        ground->stores = next;
    }
    tit_guard_free(guard, ground->changes);
    *ground = (tit_ground){0};
}

uint32_t tit_ground_find(const tit_ground *ground, uint32_t y) {
    uint32_t low = 0;
    uint32_t high = ground->count;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2U;
        if (ground->changes[middle].y < y) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low;
}
