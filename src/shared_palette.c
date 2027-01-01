#include "shared_palette.h"

#include <string.h>

#include "memory.h"
#include "sort.h"

enum {
    SHARE_SHIFT = TIT_KEY_BITS - 5, /* which leaves the bits that tell one of TIT_KEY_SHARES */
};

typedef struct join_work {
    const tit_key_list *lists;
    uint32_t count;
    size_t *places; /* where the keys of each list go in each share, share by share within a list */
    size_t starts[TIT_KEY_SHARES + 1]; /* of the shares among all keys */
    uint32_t kept[TIT_KEY_SHARES]; /* of the keys in each, once each is there only once */
    uint64_t *keys;
    uint64_t *scratch;
} join_work;

static uint32_t share_of(uint64_t key) {
    return (uint32_t)(key >> SHARE_SHIFT);
}

static void count_list(void *context, uint32_t worker, uint32_t index) {
    const join_work *w = context;
    (void)worker;
    size_t *counts = w->places + (size_t)index * TIT_KEY_SHARES;
    for (uint32_t i = 0; i < w->lists[index].count; ++i) {
        counts[share_of(w->lists[index].keys[i])] += 1U;
    }
}

static void place_list(void *context, uint32_t worker, uint32_t index) {
    const join_work *w = context;
    (void)worker;
    size_t *places = w->places + (size_t)index * TIT_KEY_SHARES;
    for (uint32_t i = 0; i < w->lists[index].count; ++i) {
        const uint64_t key = w->lists[index].keys[i];
        w->keys[places[share_of(key)]++] = key;
    }
}

/* Sorts the keys of a share, and leaves each of them once. */
static void sort_share(void *context, uint32_t worker, uint32_t index) {
    join_work *w = context;
    (void)worker;
    uint64_t *keys = w->keys + w->starts[index];
    const size_t count = w->starts[index + 1U] - w->starts[index];
    uint32_t kept = 0;
    tit_sort_keys(keys, w->scratch + w->starts[index], count, 0U, SHARE_SHIFT);
    for (size_t i = 0; i < count; ++i) {
        if (kept == 0U || keys[kept - 1U] != keys[i]) {
            keys[kept++] = keys[i];
        }
    }
    w->kept[index] = kept;
}

/* Turns the counts of all lists into places. */
static void settle_places(join_work *w) {
    size_t sum = 0;
    for (uint32_t share = 0; share < TIT_KEY_SHARES; ++share) {
        w->starts[share] = sum;
        for (uint32_t i = 0; i < w->count; ++i) {
            size_t *place = &w->places[(size_t)i * TIT_KEY_SHARES + share];
            const size_t keys = *place;
            *place = sum;
            sum += keys;
        }
    }
    w->starts[TIT_KEY_SHARES] = sum;
}

static uint32_t green_of(uint64_t key) {
    return (uint32_t)(key >> 28U);
}

static uint32_t red_of(uint64_t key) {
    return (uint32_t)(key >> 18U) & 0x3FFU;
}

/* Which of the starts is that of a key. This never goes down from one key to the next. */
static size_t start_of(const tit_shared_palette *p, uint64_t key) {
    return (size_t)(green_of(key) - p->least_green) * TIT_RED_STEPS + ((red_of(key) - p->least_red) >> p->red_shift);
}

/* Notes where the keys of each green and some reds begin, and behind them where all end. False without memory. */
static bool list_starts(tit_shared_palette *p) {
    uint32_t least = UINT32_MAX;
    uint32_t most = 0;
    for (uint32_t i = 0; i < p->count; ++i) {
        const uint32_t red = red_of(p->keys[i]);
        least = (red < least) ? red : least;
        most = (red > most) ? red : most;
    }
    if (p->count == 0U) {
        return true;
    }
    p->least_green = green_of(p->keys[0]);
    p->least_red = least;
    while ((most - least) >> p->red_shift >= TIT_RED_STEPS) {
        p->red_shift += 1U;
    }
    const size_t count = ((size_t)(green_of(p->keys[p->count - 1U]) - p->least_green) + 1U) * TIT_RED_STEPS;
    p->starts = tit_new((count + 1U) * sizeof *p->starts);
    size_t next = 0;
    for (uint32_t i = 0; p->starts != NULL && i < p->count; ++i) {
        for (const size_t own = start_of(p, p->keys[i]); next <= own; ++next) {
            p->starts[next] = i;
        }
    }
    for (; p->starts != NULL && next <= count; ++next) {
        p->starts[next] = p->count;
    }
    return p->starts != NULL;
}

void tit_drop_palette(tit_shared_palette *p) {
    tit_drop(p->keys);
    tit_drop(p->starts);
}

bool tit_join_palettes(tit_shared_palette *p, tit_pool *pool, const tit_key_list *lists, uint32_t count) {
    join_work w = {
        .lists = lists,
        .count = count,
        .places = tit_new_zeroed((size_t)count * TIT_KEY_SHARES + 1U, sizeof *w.places),
    };
    *p = (tit_shared_palette){0};
    size_t all = 1;
    for (uint32_t i = 0; i < count; ++i) {
        all += lists[i].count;
    }
    w.keys = tit_new(all * sizeof *w.keys);
    w.scratch = tit_new(all * sizeof *w.scratch);
    bool ok = w.places != NULL && w.keys != NULL && w.scratch != NULL;
    if (ok) {
        tit_pool_run(pool, count, count_list, &w);
        settle_places(&w);
        tit_pool_run(pool, count, place_list, &w);
        tit_pool_run(pool, TIT_KEY_SHARES, sort_share, &w);
        for (uint32_t i = 0; i < TIT_KEY_SHARES; ++i) {
            memmove(w.keys + p->count, w.keys + w.starts[i], w.kept[i] * sizeof *w.keys);
            p->count += w.kept[i];
        }
        p->keys = w.keys;
        ok = list_starts(p);
    } else {
        tit_drop(w.keys);
    }
    tit_drop(w.places);
    tit_drop(w.scratch);
    return ok;
}

void tit_find_places(const tit_shared_palette *p, const uint64_t *keys, uint32_t count, uint32_t *places) {
    for (uint32_t i = 0; i < count; ++i) {
        const size_t own = start_of(p, keys[i]);
        uint32_t low = p->starts[own];
        for (uint32_t left = p->starts[own + 1U] - low; left > 1U;) {
            const uint32_t half = left / 2U;
            low += (p->keys[low + half] <= keys[i]) ? half : 0U;
            left -= half;
        }
        places[i] = low;
    }
}
