#include "shared_palette.h"

#include <stdatomic.h>
#include <string.h>

#include "memory.h"
#include "sort.h"

enum {
    SHARE_SHIFT = TIT_KEY_BITS - 5, /* which leaves the bits that tell one of TIT_KEY_SHARES */
};

/* The keys that lie in one part of their range. */
typedef struct share {
    uint64_t *keys;
    size_t capacity;
    uint32_t count;
} share;

typedef struct join_work {
    const tit_key_list *lists;
    uint32_t count;
    share shares[TIT_KEY_SHARES];
    _Atomic bool failed;
} join_work;

static uint32_t share_of(uint64_t key) {
    return (uint32_t)(key >> SHARE_SHIFT);
}

static bool gather(share *s, const tit_key_list *list, uint32_t index) {
    uint64_t *keys = tit_grow(s->keys, &s->capacity, (size_t)s->count + list->count, sizeof *keys);
    if (keys == NULL) {
        return false;
    }
    s->keys = keys;
    for (uint32_t i = 0; i < list->count; ++i) { /* written each time and kept only where it belongs */
        keys[s->count] = list->keys[i];
        s->count += (uint32_t)(share_of(list->keys[i]) == index);
    }
    return true;
}

static void join_share(void *context, uint32_t worker, uint32_t index) {
    join_work *w = context;
    (void)worker;
    share *s = &w->shares[index];
    bool ok = true;
    for (uint32_t i = 0; ok && i < w->count; ++i) {
        ok = gather(s, &w->lists[i], index);
    }
    uint64_t *scratch = tit_new((s->count + 1U) * sizeof *scratch);
    if (!ok || scratch == NULL) {
        tit_drop(scratch);
        atomic_store(&w->failed, true);
        return;
    }
    tit_sort_keys(s->keys, scratch, s->count, 0U, SHARE_SHIFT);
    tit_drop(scratch);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < s->count; ++i) {
        if (kept == 0U || s->keys[kept - 1U] != s->keys[i]) {
            s->keys[kept++] = s->keys[i];
        }
    }
    s->count = kept;
}

bool tit_join_palettes(tit_shared_palette *p, tit_pool *pool, const tit_key_list *lists, uint32_t count) {
    join_work w = {.lists = lists, .count = count};
    *p = (tit_shared_palette){0};
    tit_pool_run(pool, TIT_KEY_SHARES, join_share, &w);
    for (uint32_t i = 0; i < TIT_KEY_SHARES; ++i) {
        p->starts[i] = p->count;
        p->count += w.shares[i].count;
    }
    p->starts[TIT_KEY_SHARES] = p->count;
    p->keys = tit_new(((size_t)p->count + 1U) * sizeof *p->keys);
    const bool ok = !atomic_load(&w.failed) && p->keys != NULL;
    for (uint32_t i = 0; i < TIT_KEY_SHARES; ++i) {
        if (ok && w.shares[i].count > 0U) {
            memcpy(p->keys + p->starts[i], w.shares[i].keys, w.shares[i].count * sizeof *p->keys);
        }
        tit_drop(w.shares[i].keys);
    }
    return ok;
}

void tit_find_places(const tit_shared_palette *p, const uint64_t *keys, uint32_t count, uint32_t *places) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t index = share_of(keys[i]);
        const uint64_t *low = p->keys + p->starts[index];
        size_t length = p->starts[index + 1U] - p->starts[index];
        while (length > 1U) {
            const size_t half = length / 2U;
            low += (low[half] <= keys[i]) ? half : 0U;
            length -= half;
        }
        places[i] = (uint32_t)(low - p->keys);
    }
}
