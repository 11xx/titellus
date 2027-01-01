#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE /* for madvise */
#endif

#include "memory.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>
#if defined(__linux__)
#include <sys/mman.h>
#include <sys/sysinfo.h>
#endif

#include "watched.h"

enum {
    FREE_SHARE = 8, /* one part in so many of all memory */
    UNIT = 64, /* what blocks are aligned to, and their smallest size */
    STEPS = 4, /* sizes of blocks between one power of two and the next */
    CLASSES = 160,
    PAGE = 1 << 21, /* a large page, which the system clears when it is first touched */
    PART = 1 << 18, /* what a worker takes of a page at a time */
    STEP = 1 << 12, /* sizes of larger blocks are rounded up to */
    TOUCHED_PAGES = 8, /* of a large block, by the thread that asks for it */
    READY_PAGES = 1, /* at most, that have been touched before anything asks for them */
};

#define NO_CLASS UINT32_MAX /* of a block that comes from malloc */
#define WATCHED_CLASS (UINT32_MAX - 1U) /* of one that does and that its heap keeps in a list */

/* The largest size that every sum here can bear and that has a class. */
#define MOST_SIZE ((SIZE_MAX / 4U < UINT64_C(1) << 46U) ? SIZE_MAX / 4U : (size_t)(UINT64_C(1) << 46U))

/* Large enough that calloc gets it from the system, which hands out zeros without touching them. Limits lower it. */
static const size_t RESERVATION = (size_t)1 << 27U;

/* Lies in the UNIT before the memory of a block. */
typedef struct block {
    struct block *next; /* in a list of free ones, or of all where they are watched */
    struct block **link; /* what points to a watched one; guarded by the lock of its heap */
    size_t size; /* of its memory */
    uint32_t size_class;
} block;

typedef struct reservation {
    struct reservation *next;
    size_t used;
    size_t size;
    size_t touched; /* where its pages end that have been touched ahead of use, or are being so */
} reservation;

struct tit_heap_worker {
    tit_heap *heap;
    uint8_t *at; /* the rest of its part */
    uint8_t *end;
    block *free_blocks[CLASSES];
};

struct tit_heap {
    pthread_mutex_t lock; /* guards all of this */
    pthread_cond_t prepared;
    uint8_t *at; /* the rest of the page that parts are taken from */
    uint8_t *end;
    _Atomic bool is_stopped;
    block *watched;
    reservation *reservations; /* the one in use first */
    size_t left; /* bytes that may still be taken from the system */
    bool is_limited;
    uint32_t threads;
    bool is_used; /* its memory may hold what was there before it was reset */
    bool is_preparing; /* a thread touches the last one of the pages that are touched ahead of use */
    tit_heap_worker workers[];
};

static _Thread_local tit_heap_worker *own_heap;

#if defined(MADV_HUGEPAGE)
/*
 * Whether much of the computer's memory is free. Where files that were read fill it, which is usual after some days,
 * Linux clears it and moves it about before it gives a large page, and that takes longer than large pages save.
 */
static bool has_free_memory(void) {
    struct sysinfo all;
    return sysinfo(&all) == 0 && all.freeram >= all.totalram / FREE_SHARE;
}
#endif

void tit_ask_large_pages(void *memory, size_t size) {
#if defined(MADV_HUGEPAGE)
    const size_t before = (PAGE - (uintptr_t)memory % PAGE) % PAGE;
    if (size > before && size - before >= PAGE && has_free_memory()) {
        (void)madvise((uint8_t *)memory + before, (size - before) & ~((size_t)PAGE - 1U), MADV_HUGEPAGE);
    }
#else
    (void)memory;
    (void)size;
#endif
}

static_assert(sizeof(block) <= UNIT && sizeof(reservation) <= UNIT, "headers fit in a unit");

static void drop_watched(tit_heap *heap) {
    while (heap->watched != NULL) {
        block *next = heap->watched->next;
        free(heap->watched);
        heap->watched = next;
    }
}

/* Gives reservations back to the system, but for so many of the latest ones. */
static void drop_reservations(tit_heap *heap, uint32_t kept) {
    reservation **link = &heap->reservations;
    for (; kept > 0U && *link != NULL; --kept) {
        link = &(*link)->next;
    }
    while (*link != NULL) {
        reservation *next = (*link)->next;
        heap->left += heap->is_limited ? (*link)->size : 0U;
        free(*link);
        *link = next;
    }
}

void tit_heap_close(tit_heap *heap) {
    if (heap == NULL) {
        return;
    }
    drop_reservations(heap, 0U);
    drop_watched(heap);
    pthread_cond_destroy(&heap->prepared);
    pthread_mutex_destroy(&heap->lock);
    free(heap);
}

static size_t first_page(const reservation *r) {
    const size_t used = PAGE - (uintptr_t)r % PAGE; /* so that they are pages of the system too */
    return used + ((used < UNIT) ? PAGE : 0U);
}

void tit_heap_reset(tit_heap *heap) {
    pthread_mutex_lock(&heap->lock);
    while (heap->is_preparing) { /* a page that is not to be written to later */
        pthread_cond_wait(&heap->prepared, &heap->lock);
    }
    drop_watched(heap);
    drop_reservations(heap, 1U);
    if (heap->reservations != NULL) {
        heap->reservations->used = first_page(heap->reservations);
        heap->reservations->touched = 0;
    }
    heap->at = NULL;
    heap->end = NULL;
    heap->is_used = true;
    for (uint32_t i = 0; i < heap->threads; ++i) {
        heap->workers[i] = (tit_heap_worker){.heap = heap};
    }
    pthread_mutex_unlock(&heap->lock);
}

void tit_heap_renew(tit_heap *heap) {
    tit_heap_reset(heap);
    atomic_store(&heap->is_stopped, false);
}

void tit_heap_stop(tit_heap *heap) {
    atomic_store(&heap->is_stopped, true);
}

bool tit_heap_is_stopped(tit_heap *heap) {
    return atomic_load_explicit(&heap->is_stopped, memory_order_relaxed);
}

tit_heap_worker *tit_heap_enter(tit_heap *heap, uint32_t worker) {
    tit_heap_worker *former = own_heap;
    own_heap = (heap != NULL) ? &heap->workers[worker] : NULL;
    return former;
}

void tit_heap_leave(tit_heap_worker *former) {
    own_heap = former;
}

bool tit_ask_caller(bool (*cancelled)(void *context), void *context) {
    tit_heap_worker *former = tit_heap_enter(NULL, 0U);
    const bool stops = cancelled(context);
    tit_heap_leave(former);
    return stops;
}

/* The class of blocks that hold this much, and how much they hold. */
static uint32_t class_of(size_t *size) {
    size_t units = (*size + UNIT - 1U) / UNIT;
    if (units <= STEPS) {
        *size = ((units == 0U) ? 1U : units) * UNIT;
        return (uint32_t)(*size / UNIT) - 1U;
    }
    const uint32_t whole = 63U - (uint32_t)__builtin_clzll(units - 1U);
    const size_t step = (size_t)1 << (whole - 2U);
    units = (units + step - 1U) & ~(step - 1U);
    *size = units * UNIT;
    return (whole - 2U) * STEPS + (uint32_t)((units - ((size_t)1 << whole)) / step) + STEPS - 1U;
}

/* Whether the next so many bytes of whole pages reach into the one that a thread touches. The lock is held. */
static bool is_in_use(const tit_heap *heap, size_t size) {
    return heap->is_preparing && heap->reservations->used + size >= heap->reservations->touched;
}

/*
 * Takes whole pages, all zeros unless the heap has been reset, from the reservation, and tells how much at their start
 * has been touched. The lock is held, but let go of while one of these pages is being touched.
 */
static uint8_t *reserve(tit_heap *heap, size_t size, size_t *touched) {
    size = (size + PAGE - 1U) & ~((size_t)PAGE - 1U);
    while (is_in_use(heap, size)) {
        pthread_cond_wait(&heap->prepared, &heap->lock);
    }
    reservation *r = heap->reservations;
    if (r == NULL || r->size - r->used < size) {
        const size_t least = size + 2U * PAGE; /* with what the header and the start of a page may take */
        size_t larger = (least > RESERVATION) ? least : RESERVATION;
        larger = (larger > heap->left) ? heap->left : larger;
        if (larger < least) {
            return NULL;
        }
        r = calloc(1, larger);
        if (r == NULL) {
            return NULL;
        }
        tit_ask_large_pages(r, larger);
        r->size = larger;
        r->used = first_page(r);
        r->next = heap->reservations;
        heap->reservations = r;
        heap->left -= heap->is_limited ? larger : 0U;
    }
    uint8_t *memory = (uint8_t *)r + r->used;
    *touched = (r->touched > r->used) ? r->touched - r->used : 0U;
    r->used += size;
    return memory;
}

/*
 * Makes the system clear the first pages of some memory now, but for those that it has cleared. It would do so once
 * for each of the threads that touch a page at the same time, and keep one.
 */
static void touch(uint8_t *memory, size_t touched, size_t size) {
    for (size_t at = touched; memory != NULL && at < size && at < (size_t)TOUCHED_PAGES * PAGE; at += PAGE) {
        *(volatile uint8_t *)(memory + at) = 0U;
    }
}

/* The bytes from one place to another, both of which may be null. */
static size_t room_between(const uint8_t *at, const uint8_t *end) {
    return (at != NULL) ? (size_t)(end - at) : 0U;
}

/* Lets parts be taken from behind a block that does not fill its last page, if that is more than there is for them. */
static void keep_rest(tit_heap *heap, uint8_t *pages, size_t size) {
    const size_t used = (size + UNIT - 1U) & ~((size_t)UNIT - 1U);
    const size_t whole = (size + PAGE - 1U) & ~((size_t)PAGE - 1U);
    if (pages != NULL && whole - used > room_between(heap->at, heap->end)) {
        heap->at = pages + used;
        heap->end = pages + whole;
    }
}

/* Takes a part of a page. If the one in use has no room for it, the one with more room left is used from then on. */
static uint8_t *take_part(tit_heap *heap, size_t size) {
    pthread_mutex_lock(&heap->lock);
    while (room_between(heap->at, heap->end) < size && is_in_use(heap, PAGE)) { /* another may bring a page meanwhile */
        pthread_cond_wait(&heap->prepared, &heap->lock);
    }
    if (room_between(heap->at, heap->end) < size) {
        size_t touched = 0;
        uint8_t *page = reserve(heap, PAGE, &touched);
        touch(page, touched, PAGE);
        if (page != NULL && page == heap->end) { /* right behind the one in use, so nothing of that is lost */
            heap->end += PAGE;
        } else if (page != NULL && PAGE - size > room_between(heap->at, heap->end)) {
            heap->at = page;
            heap->end = page + PAGE;
        } else {
            pthread_mutex_unlock(&heap->lock);
            return page;
        }
    }
    uint8_t *memory = heap->at;
    heap->at += size;
    pthread_mutex_unlock(&heap->lock);
    return memory;
}

bool tit_heap_prepare(tit_heap *heap) {
    pthread_mutex_lock(&heap->lock);
    reservation *r = heap->reservations;
    size_t at = 0;
    if (r != NULL && !heap->is_preparing) {
        at = (r->touched > r->used) ? r->touched : r->used;
        at = (at - r->used < (size_t)READY_PAGES * PAGE && r->size - at >= PAGE) ? at : 0U;
    }
    if (at != 0U) {
        r->touched = at + PAGE;
        heap->is_preparing = true;
        pthread_mutex_unlock(&heap->lock);
        touch((uint8_t *)r + at, 0U, PAGE);
        pthread_mutex_lock(&heap->lock);
        heap->is_preparing = false;
        pthread_cond_broadcast(&heap->prepared);
    }
    pthread_mutex_unlock(&heap->lock);
    return at != 0U;
}

tit_heap *tit_heap_open(uint32_t threads, size_t most) {
    tit_heap *heap = calloc(1, sizeof *heap + threads * sizeof heap->workers[0]);
    if (heap != NULL) {
        pthread_mutex_init(&heap->lock, NULL);
        pthread_cond_init(&heap->prepared, NULL);
        heap->threads = threads;
        heap->left = most;
        heap->is_limited = most != TIT_HEAP_UNLIMITED;
        for (uint32_t i = 0; i < threads; ++i) {
            heap->workers[i].heap = heap;
        }
    }
    return heap;
}

static uint8_t *memory_of(block *b) {
    return (uint8_t *)b + UNIT;
}

static block *block_of(void *memory) {
    return (block *)(void *)((uint8_t *)memory - UNIT);
}

/* A free block that is large enough and not much larger, or null. */
static block *take_free(tit_heap_worker *w, uint32_t size_class) {
    const uint32_t last = (size_class < CLASSES - STEPS) ? size_class + STEPS : CLASSES - 1U;
    for (uint32_t i = size_class; i <= last; ++i) {
        block *b = w->free_blocks[i];
        if (b != NULL) {
            w->free_blocks[i] = b->next;
            return b;
        }
    }
    return NULL;
}

/* A block that is free, or a new one, which is_new tells. */
static void *take(tit_heap_worker *w, size_t size, bool touches, bool *is_new) {
    const uint32_t size_class = class_of(&size);
    block *b = take_free(w, size_class);
    *is_new = b == NULL;
    if (b != NULL) {
        return memory_of(b);
    }
    const size_t whole = size + UNIT;
    /* Other threads need not wait while a page that is still untouched is cleared, so it is not one that they share. */
    if (whole > PAGE || (whole > PART && !touches && w->heap->threads > 1U)) {
        pthread_mutex_lock(&w->heap->lock);
        size_t touched = 0;
        uint8_t *pages = reserve(w->heap, whole, &touched);
        keep_rest(w->heap, pages, whole);
        pthread_mutex_unlock(&w->heap->lock);
        touch(pages, touched, touches ? whole : UNIT);
        b = (block *)(void *)pages;
    } else if (whole > PART) {
        b = (block *)(void *)take_part(w->heap, (whole + STEP - 1U) & ~((size_t)STEP - 1U));
    } else {
        if (room_between(w->at, w->end) < whole) {
            w->at = take_part(w->heap, PART);
            w->end = (w->at != NULL) ? w->at + PART : NULL;
        }
        b = (block *)(void *)w->at;
        w->at = (b != NULL) ? w->at + whole : NULL;
    }
    if (b == NULL) {
        return NULL;
    }
    b->size = size;
    b->size_class = size_class;
    return memory_of(b);
}

static void *take_plain(tit_heap *heap, size_t size, bool zeroed) {
    uint8_t *memory = zeroed ? calloc(1, size + UNIT) : malloc(size + UNIT);
    if (memory == NULL) {
        return NULL;
    }
    block *b = (block *)(void *)memory;
    b->size = size;
    b->size_class = (heap != NULL) ? WATCHED_CLASS : NO_CLASS;
    if (heap != NULL) {
        pthread_mutex_lock(&heap->lock);
        b->next = heap->watched;
        b->link = &heap->watched;
        if (b->next != NULL) {
            b->next->link = &b->next;
        }
        heap->watched = b;
        pthread_mutex_unlock(&heap->lock);
    }
    return memory_of(b);
}

static void *new_plain(size_t size, bool touches) {
    if (size > MOST_SIZE || (own_heap != NULL && tit_heap_is_stopped(own_heap->heap))) {
        return NULL;
    }
    if (own_heap == NULL || TIT_WATCHED) {
        return take_plain((own_heap != NULL) ? own_heap->heap : NULL, size, false);
    }
    bool is_new = false;
    void *memory = take(own_heap, size, touches, &is_new);
    return (memory == NULL && own_heap->heap->is_limited) ? take_plain(NULL, size, false) : memory;
}

void *tit_new(size_t size) {
    return new_plain(size, true);
}

void *tit_new_untouched(size_t size) {
    return new_plain(size, false);
}

void *tit_new_zeroed(size_t count, size_t size) {
    if (size != 0U && count > MOST_SIZE / size) {
        return NULL;
    }
    if (own_heap != NULL && tit_heap_is_stopped(own_heap->heap)) {
        return NULL;
    }
    if (own_heap == NULL || TIT_WATCHED) {
        return take_plain((own_heap != NULL) ? own_heap->heap : NULL, count * size, true);
    }
    bool is_new = false;
    void *memory = take(own_heap, count * size, true, &is_new);
    if (memory == NULL && own_heap->heap->is_limited) {
        return take_plain(NULL, count * size, true);
    }
    if (memory != NULL && (!is_new || own_heap->heap->is_used)) {
        memset(memory, 0, count * size);
    }
    return memory;
}

void *tit_resize(void *memory, size_t size) {
    if (memory == NULL) {
        return tit_new(size);
    }
    const size_t old = block_of(memory)->size;
    if (size <= old) {
        return memory;
    }
    void *larger = tit_new(size);
    if (larger != NULL) {
        memcpy(larger, memory, old);
        tit_drop(memory);
    }
    return larger;
}

void tit_drop(void *memory) {
    if (memory == NULL) {
        return;
    }
    block *b = block_of(memory);
    if (b->size_class == NO_CLASS) {
        free(b);
    } else if (own_heap == NULL) {
        return; /* its heap is about to be closed */
    } else if (b->size_class == WATCHED_CLASS) {
        pthread_mutex_lock(&own_heap->heap->lock);
        *b->link = b->next;
        if (b->next != NULL) {
            b->next->link = b->link;
        }
        pthread_mutex_unlock(&own_heap->heap->lock);
        free(b);
    } else {
        b->next = own_heap->free_blocks[b->size_class];
        own_heap->free_blocks[b->size_class] = b;
    }
}
