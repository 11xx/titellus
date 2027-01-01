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
    const bool ok = w.places != NULL && w.keys != NULL && w.scratch != NULL;
    if (ok) {
        tit_pool_run(pool, count, count_list, &w);
        settle_places(&w);
        tit_pool_run(pool, count, place_list, &w);
        tit_pool_run(pool, TIT_KEY_SHARES, sort_share, &w);
        for (uint32_t i = 0; i < TIT_KEY_SHARES; ++i) {
            memmove(w.keys + p->count, w.keys + w.starts[i], w.kept[i] * sizeof *w.keys);
            p->starts[i] = p->count;
            p->count += w.kept[i];
        }
        p->starts[TIT_KEY_SHARES] = p->count;
        p->keys = w.keys;
    } else {
        tit_drop(w.keys);
    }
    tit_drop(w.places);
    tit_drop(w.scratch);
    return ok;
}

/* The last of some sorted keys that is not above a given one. The first of them is not. */
static const uint64_t *find_key(const uint64_t *low, const uint64_t *end, uint64_t key) {
    size_t length = (size_t)(end - low);
    while (length > 1U) {
        const size_t half = length / 2U;
        low += (low[half] <= key) ? half : 0U;
        length -= half;
    }
    return low;
}

void tit_find_places(const tit_shared_palette *p, const uint64_t *keys, uint32_t count, uint32_t *places) {
    enum { NEAR = 16 }; /* keys behind the last one that are looked at first, as most lists go up for a while */
    const uint64_t *last = p->keys;
    const uint64_t *end = p->keys + p->count;
    for (uint32_t i = 0; i < count; ++i) {
        if (*last <= keys[i] && end - last > NEAR && keys[i] < last[NEAR]) {
            last = find_key(last, last + NEAR, keys[i]);
        } else {
            const uint32_t share = share_of(keys[i]);
            last = find_key(p->keys + p->starts[share], p->keys + p->starts[share + 1U], keys[i]);
        }
        places[i] = (uint32_t)(last - p->keys);
    }
}
