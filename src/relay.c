#include "relay.h"

enum { CLEARLY = 8 /* the share of what is left of a piece that makes a difference */ };

void tit_relay_open(tit_relay *r) {
    pthread_mutex_init(&r->lock, NULL);
    pthread_cond_init(&r->wake, NULL);
    r->unfinished = r->count;
}

void tit_relay_close(tit_relay *r) {
    pthread_cond_destroy(&r->wake);
    pthread_mutex_destroy(&r->lock);
}

/* Whether what has been begun goes first, since there are enough new pieces, or has to. */
static bool finishes(const tit_relay *r) {
    return r->keeps || r->count - r->next >= r->threads;
}

/* Whether a resting piece can. The gate of one that is taken may be changing, so callers look at the state first. */
static bool can_go_on(const tit_relay_piece *p, uint32_t kind) {
    return (kind == 0U || p->kind == kind) && (p->gate == NULL || atomic_load(p->gate));
}

/* The piece that is best taken next, or count. Only of the kind, if that is not 0. */
static uint32_t find_piece(const tit_relay *r, uint32_t last, uint32_t kind, uint32_t former) {
    uint32_t best = r->count;
    const bool is_orderly = finishes(r);
    for (uint32_t i = 0; i < r->next; ++i) {
        const tit_relay_piece *p = &r->pieces[i];
        if (p->state != TIT_RELAY_RESTING || !can_go_on(p, kind)) {
            continue;
        }
        if (best == r->count || (is_orderly ? p->left < r->pieces[best].left : p->left > r->pieces[best].left)) {
            best = i;
        }
    }
    const bool is_new_there =
        r->next < r->count && (r->next <= last || !is_orderly) && (kind == 0U || r->pieces[r->next].kind == kind);
    const bool is_new_better =
        is_new_there && (best == r->count || (!is_orderly && r->pieces[r->next].left > r->pieces[best].left));
    best = is_new_better ? r->next : best;
    const bool is_former_fine = former < r->next && r->pieces[former].state == TIT_RELAY_RESTING &&
                                can_go_on(&r->pieces[former], kind) &&
                                r->pieces[best].left - r->pieces[former].left <= r->pieces[best].left / CLEARLY;
    return (!is_orderly && is_former_fine) ? former : best;
}

static void take_piece(tit_relay *r, uint32_t i) {
    r->next += (i == r->next) ? 1U : 0U;
    r->pieces[i].state = TIT_RELAY_TAKEN;
}

uint32_t tit_relay_take(tit_relay *r, uint32_t last, uint32_t taken[TIT_RELAY_PAIR], uint32_t had) {
    const uint32_t former[TIT_RELAY_PAIR] = {(had > 0U) ? taken[0] : UINT32_MAX, (had > 1U) ? taken[1] : UINT32_MAX};
    uint32_t count = 0;
    pthread_mutex_lock(&r->lock);
    while (!r->is_over) {
        taken[0] = find_piece(r, last, 0U, former[0]);
        if (taken[0] < r->count) {
            count = 1;
            take_piece(r, taken[0]);
            break;
        }
        if (r->next < r->count || r->unfinished <= r->working) { /* then the others have one each at most */
            break;
        }
        r->waiting += 1U;
        pthread_cond_wait(&r->wake, &r->lock);
        r->waiting -= 1U;
    }
    const uint32_t kind = (count > 0U) ? r->pieces[taken[0]].kind : 0U;
    if (kind != 0U && !r->keeps && r->unfinished >= TIT_RELAY_PAIR * r->threads) {
        taken[1] = find_piece(r, UINT32_MAX, kind, former[1]);
        if (taken[1] < r->count) {
            count = 2;
            take_piece(r, taken[1]);
        }
    }
    r->working += (count > 0U) ? 1U : 0U;
    pthread_mutex_unlock(&r->lock);
    return count;
}

void tit_relay_give(tit_relay *r, const uint32_t *taken, uint32_t count) {
    pthread_mutex_lock(&r->lock);
    for (uint32_t i = 0; i < count; ++i) {
        tit_relay_piece *p = &r->pieces[taken[i]];
        p->state = (p->left == 0U) ? TIT_RELAY_DONE : TIT_RELAY_RESTING;
        r->unfinished -= (p->left == 0U) ? 1U : 0U;
    }
    r->working -= 1U;
    if (r->waiting > 0U) {
        pthread_cond_broadcast(&r->wake);
    }
    pthread_mutex_unlock(&r->lock);
}

void tit_relay_wake(tit_relay *r) {
    pthread_mutex_lock(&r->lock);
    pthread_cond_broadcast(&r->wake);
    pthread_mutex_unlock(&r->lock);
}

void tit_relay_end(tit_relay *r) {
    pthread_mutex_lock(&r->lock);
    r->is_over = true;
    pthread_cond_broadcast(&r->wake);
    pthread_mutex_unlock(&r->lock);
}
