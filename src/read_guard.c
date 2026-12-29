#include "read_guard.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "memory.h"
#include "watched.h"

enum {
    ALIGNMENT = 64,
};

/* Stands right before each piece of memory. */
typedef struct label {
    size_t bytes;
    uint32_t shift; /* from the start of what the system gave */
    uint32_t from_heap;
} label;

void tit_guard_init(tit_guard *guard, size_t memory, const titellus_options *options) {
    atomic_init(&guard->used, 0U);
    guard->memory = memory;
    atomic_init(&guard->is_short, false);
    guard->is_brief = false;
    atomic_init(&guard->work, 0);
    atomic_init(&guard->failure, (int)TITELLUS_OK);
    guard->cancelled = (options != NULL) ? options->cancelled : NULL;
    guard->cancel_context = (options != NULL) ? options->cancel_context : NULL;
}

void tit_guard_start(tit_guard *guard, uint64_t work) {
    atomic_store(&guard->work, (work > (uint64_t)INT64_MAX / 2U) ? INT64_MAX / 2 : (int64_t)work);
    atomic_store(&guard->failure, (int)TITELLUS_OK);
    atomic_store(&guard->is_short, false);
}

static label label_of(const void *memory) {
    label l;
    memcpy(&l, (const unsigned char *)memory - sizeof l, sizeof l);
    return l;
}

typedef enum loan {
    LOAN_PLAIN,
    LOAN_ZEROED,
    LOAN_BRIEF,
    LOAN_UNTOUCHED,
} loan;

/* Large pieces that calloc clears cost nothing until they are touched. */
static void *lend(tit_guard *guard, size_t count, size_t size, loan kind) {
    const size_t extra = sizeof(label) + ALIGNMENT;
    const bool zero = kind == LOAN_ZEROED;
    const bool from_heap = kind == LOAN_BRIEF || guard->is_brief;
    if (count > (SIZE_MAX / 2U - extra) / size) {
        tit_guard_fail(guard, TITELLUS_TOO_LARGE);
        return NULL;
    }
    const size_t bytes = count * size + extra;
    if (atomic_fetch_add(&guard->used, bytes) + bytes > guard->memory) {
        atomic_fetch_sub(&guard->used, bytes);
        atomic_store(&guard->is_short, true);
        tit_guard_fail(guard, TITELLUS_TOO_LARGE);
        return NULL;
    }
    unsigned char *raw = NULL;
    if (from_heap) {
        raw = zero ? tit_new_zeroed(1U, bytes) : (kind == LOAN_UNTOUCHED) ? tit_new_untouched(bytes) : tit_new(bytes);
    } else {
        raw = zero ? calloc(1, bytes) : malloc(bytes);
    }
    if (raw == NULL) {
        atomic_fetch_sub(&guard->used, bytes);
        tit_guard_fail(guard, TITELLUS_NO_MEMORY);
        return NULL;
    }
    label l = {.bytes = bytes, .shift = sizeof(label), .from_heap = from_heap ? 1U : 0U};
    l.shift += (uint32_t)((ALIGNMENT - ((uintptr_t)raw + l.shift) % ALIGNMENT) % ALIGNMENT);
    unsigned char *memory = raw + l.shift;
    memcpy(memory - sizeof l, &l, sizeof l);
    tit_forbid(memory + count * size, ALIGNMENT + sizeof l - l.shift);
    return memory;
}

void *tit_guard_alloc(tit_guard *guard, size_t count, size_t size) {
    return lend(guard, count, size, LOAN_PLAIN);
}

void *tit_guard_alloc_untouched(tit_guard *guard, size_t count, size_t size) {
    return lend(guard, count, size, LOAN_UNTOUCHED);
}

void *tit_guard_alloc_briefly(tit_guard *guard, size_t count, size_t size) {
    return lend(guard, count, size, LOAN_BRIEF);
}

void *tit_guard_calloc(tit_guard *guard, size_t count, size_t size) {
    return lend(guard, count, size, LOAN_ZEROED);
}

void *tit_guard_grow(tit_guard *guard, void *old, size_t count, size_t size) {
    void *memory = lend(guard, count, size, LOAN_PLAIN);
    if (memory != NULL && old != NULL) {
        const size_t had = label_of(old).bytes - sizeof(label) - ALIGNMENT;
        const size_t has = count * size;
        memcpy(memory, old, (had < has) ? had : has);
        tit_guard_free(guard, old);
    }
    return memory;
}

void tit_guard_free(tit_guard *guard, void *memory) {
    if (memory == NULL) {
        return;
    }
    const label l = label_of(memory);
    atomic_fetch_sub(&guard->used, l.bytes);
    unsigned char *raw = (unsigned char *)memory - l.shift;
    if (l.from_heap != 0U) {
        tit_drop(raw);
    } else {
        free(raw);
    }
}

bool tit_guard_spend(tit_guard *guard, uint64_t samples) {
    const int64_t cost = (samples > (uint64_t)INT64_MAX / 4U) ? INT64_MAX / 4 : (int64_t)samples;
    if (atomic_fetch_sub_explicit(&guard->work, cost, memory_order_relaxed) < cost) {
        atomic_store_explicit(&guard->work, 0, memory_order_relaxed);
        tit_guard_fail(guard, TITELLUS_TOO_LARGE);
        return false;
    }
    if (guard->cancelled != NULL && tit_ask_caller(guard->cancelled, guard->cancel_context)) {
        tit_guard_fail(guard, TITELLUS_CANCELLED);
        return false;
    }
    return atomic_load_explicit(&guard->failure, memory_order_relaxed) == (int)TITELLUS_OK;
}

titellus_status tit_guard_fail(tit_guard *guard, titellus_status status) {
    int none = (int)TITELLUS_OK;
    if (atomic_compare_exchange_strong(&guard->failure, &none, (int)status)) {
        return status;
    }
    return (titellus_status)none;
}

titellus_status tit_guard_status(tit_guard *guard) {
    return (titellus_status)atomic_load(&guard->failure);
}
