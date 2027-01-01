#include "read_turns.h"

enum {
    ROWS = 16, /* of a set that are read before the thread looks around */
    MOST_STORED = 4 * ROWS, /* when more were read before their colours were there */
    COST_READ = 4, /* of a row, when storing it costs 1 */
};

/* A set on its way, which belongs to the thread that has taken it. */
typedef struct turn {
    tit_number_set *set; /* or null, as long as it is new and when it is done */
    bool is_started;
    tit_number_target targets[TIT_LANES];
    uint32_t whole; /* what it costs, in the unit of COST_READ */
} turn;

struct tit_turns {
    const tit_frame_context *c;
    tit_read_frame *frame;
    const tit_turns_set *sets;
    tit_turns_way way;
    tit_tint_kind kind;
    tit_tints shared; /* none for a frame whose groups bring their own colours */
    turn *turns;
    uint32_t count;
    _Atomic bool is_palette_taken; /* the one that groups share, which is read beside the first of them */
    _Atomic bool has_palette;
};

static uint32_t rows_of(const tit_frame_header *f, const tit_turns_set *set) {
    uint32_t rows = 0;
    for (uint32_t i = 0; i < set->count; ++i) {
        const uint32_t height = tit_area_of_group(f, set->groups[i]).height;
        rows = (height > rows) ? height : rows;
    }
    return rows;
}

tit_turns *tit_turns_open(const tit_frame_context *c, tit_read_frame *frame, const tit_turns_set *sets, uint32_t count,
                          const tit_tint_kind *kind, const tit_turns_way *way) {
    tit_turns *t = tit_guard_calloc(c->guard, 1U, sizeof *t);
    turn *turns = tit_guard_calloc(c->guard, (size_t)count + 1U, sizeof *turns);
    if (t == NULL || turns == NULL) {
        tit_guard_free(c->guard, t);
        tit_guard_free(c->guard, turns);
        return NULL;
    }
    for (uint32_t i = 0; i < count; ++i) {
        turns[i].whole = rows_of(&frame->header, &sets[i]) * (COST_READ + 1U) + 1U;
    }
    t->c = c;
    t->frame = frame;
    t->sets = sets;
    t->way = *way;
    t->kind = *kind;
    t->turns = turns;
    t->count = count;
    return t;
}

void tit_turns_close(tit_turns *t) {
    if (t == NULL) {
        return;
    }
    tit_guard *guard = t->c->guard;
    for (uint32_t i = 0; i < t->count; ++i) {
        tit_number_set_close(guard, t->turns[i].set);
    }
    tit_tints_close(guard, &t->shared);
    tit_guard_free(guard, t->turns);
    tit_guard_free(guard, t);
}

bool tit_turns_prepare(tit_turns *t) {
    if (atomic_exchange(&t->is_palette_taken, true)) {
        return false;
    }
    const titellus_status status = tit_frame_read_late(t->c, t->frame);
    if (status != TITELLUS_OK) {
        tit_guard_fail(t->c->guard, status);
    } else if (t->frame->shared.transform_count > 0U) {
        t->shared = tit_tints_mix(t->c->guard, &t->frame->shared.planes[0], &t->kind);
    }
    atomic_store(&t->has_palette, true);
    return true;
}

const _Atomic bool *tit_turns_gate(const tit_turns *t) {
    return &t->has_palette;
}

static titellus_status store_rows(tit_turns *t, uint32_t index) {
    turn *u = &t->turns[index];
    if (!u->is_started) {
        u->is_started = true;
        t->way.start(t->way.context, index, u->targets);
    }
    return tit_number_set_store(t->c->guard, u->set, &t->kind, &t->shared, u->targets, MOST_STORED);
}

static titellus_status finish_set(tit_turns *t, uint32_t index) {
    bool done[TIT_LANES];
    tit_number_set_check(t->turns[index].set, done);
    tit_number_set_close(t->c->guard, t->turns[index].set);
    t->turns[index].set = NULL;
    return t->way.finish(t->way.context, index, done);
}

titellus_status tit_turns_go_on(tit_turns *t, const uint32_t *taken, uint32_t count, tit_turns_rest *rest) {
    tit_number_set *sets[TIT_NUMBER_SETS] = {NULL};
    const bool has_palette = atomic_load(&t->has_palette);
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        turn *u = &t->turns[taken[i]];
        if (u->set == NULL) {
            const tit_turns_set *s = &t->sets[taken[i]];
            status = tit_number_set_open(t->c, t->frame, t->frame->lanes->numbers, s->groups, s->count, &u->set);
        }
        sets[i] = u->set;
    }
    if (status == TITELLUS_OK) {
        tit_number_sets_read(sets, count, ROWS);
    }
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        status = has_palette ? store_rows(t, taken[i]) : TITELLUS_OK;
        uint32_t stored = 0;
        const uint32_t read = tit_number_set_rows(sets[i], &stored);
        const uint32_t left = read * COST_READ + stored;
        const bool is_done = has_palette && left == 0U;
        rest[i].waits = !has_palette && read == 0U;
        rest[i].parts =
            is_done ? 0U : 1U + (uint32_t)((uint64_t)left * (TIT_TURN_PARTS - 1U) / t->turns[taken[i]].whole);
        if (status == TITELLUS_OK && is_done) {
            status = finish_set(t, taken[i]);
        }
    }
    return status;
}
