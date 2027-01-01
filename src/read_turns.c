#include "read_turns.h"

#include <pthread.h>

enum {
    ROWS = 16, /* of a set that are read before the thread looks around */
    MOST_STORED = 4 * ROWS, /* when more were read before their colours were there */
    COST_READ = 4, /* of a row, when storing it costs 1 */
};

typedef enum set_state {
    SET_NEW = 0,
    SET_RESTING,
    SET_TAKEN,
    SET_DONE,
} set_state;

/* A set on its way. A thread that has taken it needs no lock for all but its state. */
typedef struct turn {
    tit_number_set *set; /* or null, as long as it is new and when it is done */
    set_state state;
    uint32_t left; /* about what it still costs */
    bool is_read; /* and waits for colours */
    bool is_started;
    tit_number_target targets[TIT_LANES];
} turn;

/* The palette that groups share is read beside the first of them. */
typedef enum palette_state {
    PALETTE_LEFT = 0,
    PALETTE_TAKEN,
    PALETTE_READY,
} palette_state;

struct tit_turns {
    const tit_frame_context *c;
    tit_read_frame *frame;
    const tit_turns_set *sets;
    tit_turns_way way;
    tit_tint_kind kind;
    tit_tints shared; /* none for a frame whose groups bring their own colours */
    turn *turns;
    uint32_t count;
    uint32_t threads;
    bool evens;
    pthread_mutex_t lock; /* guards what follows, and the states */
    pthread_cond_t wake; /* when the palette is ready, or a thread has worked on some sets */
    palette_state palette;
    uint32_t next; /* the first new set; those behind it are new, too */
    uint32_t unfinished;
    uint32_t working; /* threads that have taken sets */
    uint32_t waiting;
};

tit_turns *tit_turns_open(const tit_frame_context *c, tit_read_frame *frame, const tit_turns_set *sets, uint32_t count,
                          uint32_t threads, bool evens, const tit_tint_kind *kind, const tit_turns_way *way) {
    tit_turns *t = tit_guard_calloc(c->guard, 1U, sizeof *t);
    turn *turns = tit_guard_calloc(c->guard, (size_t)count + 1U, sizeof *turns);
    if (t == NULL || turns == NULL) {
        tit_guard_free(c->guard, t);
        tit_guard_free(c->guard, turns);
        return NULL;
    }
    *t = (tit_turns){
        .c = c,
        .frame = frame,
        .sets = sets,
        .way = *way,
        .kind = *kind,
        .turns = turns,
        .count = count,
        .threads = threads,
        .evens = evens,
        .unfinished = count,
    };
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t rows = 0;
        for (uint32_t k = 0; k < sets[i].count; ++k) {
            const uint32_t height = tit_area_of_group(&frame->header, sets[i].groups[k]).height;
            rows = (height > rows) ? height : rows;
        }
        turns[i].left = rows * (COST_READ + 1U);
    }
    pthread_mutex_init(&t->lock, NULL);
    pthread_cond_init(&t->wake, NULL);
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
    pthread_cond_destroy(&t->wake);
    pthread_mutex_destroy(&t->lock);
    tit_tints_close(guard, &t->shared);
    tit_guard_free(guard, t->turns);
    tit_guard_free(guard, t);
}

/* Reads and mixes the colours that all groups share, or pick from. */
static void prepare_palette(tit_turns *t) {
    const titellus_status status = tit_frame_read_late(t->c, t->frame);
    if (status != TITELLUS_OK) {
        tit_guard_fail(t->c->guard, status);
    } else if (t->frame->shared.transform_count > 0U) {
        t->shared = tit_tints_mix(t->c->guard, &t->frame->shared.planes[0], &t->kind);
    }
}

static bool can_take(const tit_turns *t, const turn *u) {
    return u->state == SET_RESTING && (!u->is_read || t->palette == PALETTE_READY);
}

/* The set that is best taken next, or count. These are called with the lock held. */
static uint32_t find_set(const tit_turns *t) {
    uint32_t best = t->count;
    /* While there is enough to start for all, what has been started is finished first: so few sets are open at once. */
    const bool finishes = !t->evens || t->count - t->next >= t->threads;
    for (uint32_t i = 0; i < t->next; ++i) {
        const turn *u = &t->turns[i];
        if (can_take(t, u) && (best == t->count || (u->left > t->turns[best].left) != finishes)) {
            best = i;
        }
    }
    const bool has_new = t->next < t->count;
    return (has_new && (best == t->count || (!finishes && t->turns[t->next].left > t->turns[best].left))) ? t->next
                                                                                                          : best;
}

static uint32_t take_sets(tit_turns *t, uint32_t taken[TIT_NUMBER_SETS]) {
    const uint32_t most = (t->unfinished >= TIT_NUMBER_SETS * t->threads) ? TIT_NUMBER_SETS : 1U;
    uint32_t count = 0;
    for (; count < most; ++count) {
        const uint32_t i = find_set(t);
        if (i == t->count) {
            break;
        }
        t->next += (i == t->next) ? 1U : 0U;
        t->turns[i].state = SET_TAKEN;
        taken[count] = i;
    }
    return count;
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

/* Takes some sets a few rows further, without the lock. */
static void work_on(tit_turns *t, const uint32_t *taken, uint32_t count, bool has_palette) {
    tit_number_set *sets[TIT_NUMBER_SETS];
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
        turn *u = &t->turns[taken[i]];
        status = has_palette ? store_rows(t, taken[i]) : TITELLUS_OK;
        uint32_t stored = 0;
        const uint32_t read = tit_number_set_rows(u->set, &stored);
        u->left = read * COST_READ + stored;
        u->is_read = read == 0U;
        if (status == TITELLUS_OK && u->left == 0U && has_palette) {
            status = finish_set(t, taken[i]);
        }
    }
    if (status != TITELLUS_OK) {
        tit_guard_fail(t->c->guard, status);
    }
}

void tit_turns_help(tit_turns *t) {
    pthread_mutex_lock(&t->lock);
    if (t->palette == PALETTE_LEFT) {
        t->palette = PALETTE_TAKEN;
        pthread_mutex_unlock(&t->lock);
        prepare_palette(t);
        pthread_mutex_lock(&t->lock);
        t->palette = PALETTE_READY;
        pthread_cond_broadcast(&t->wake);
    }
    while (tit_guard_status(t->c->guard) == TITELLUS_OK) {
        uint32_t taken[TIT_NUMBER_SETS];
        const uint32_t count = take_sets(t, taken);
        if (count == 0U) {
            if (t->unfinished <= t->working) {
                break; /* one is left for each of the others at most */
            }
            t->waiting += 1U;
            pthread_cond_wait(&t->wake, &t->lock);
            t->waiting -= 1U;
            continue;
        }
        const bool has_palette = t->palette == PALETTE_READY;
        t->working += 1U;
        pthread_mutex_unlock(&t->lock);
        work_on(t, taken, count, has_palette);
        pthread_mutex_lock(&t->lock);
        t->working -= 1U;
        for (uint32_t i = 0; i < count; ++i) {
            turn *u = &t->turns[taken[i]];
            const bool is_done = u->set == NULL;
            u->state = is_done ? SET_DONE : SET_RESTING;
            t->unfinished -= is_done ? 1U : 0U;
        }
        if (t->waiting > 0U) {
            pthread_cond_broadcast(&t->wake);
        }
    }
    pthread_mutex_unlock(&t->lock);
}
