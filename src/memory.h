#ifndef TIT_MEMORY_H
#define TIT_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Memory for the threads of a pool. Each takes it in parts out of one large reservation, of which only what is used
 * costs anything, and all of it goes back at once. Threads without a heap use malloc.
 */
typedef struct tit_heap tit_heap;
typedef struct tit_heap_worker tit_heap_worker;

#define TIT_HEAP_UNLIMITED SIZE_MAX

/*
 * most is how many bytes the heap may take from the system, used or not. Beyond that it takes blocks from malloc, which
 * have to be dropped each.
 */
tit_heap *tit_heap_open(uint32_t threads, size_t most);
void tit_heap_close(tit_heap *heap);

/*
 * Asks the system for large pages behind the whole ones of these, before they are first touched. Many systems give them
 * only to memory that asks. It is no error where there are none, and while little memory is free it does not ask.
 */
void tit_ask_large_pages(void *memory, size_t size);

/* Takes back all memory that the heap gave, and keeps it for what it gives from then on. Nobody may be using it. */
void tit_heap_reset(tit_heap *heap);

/* The same after a use that may have been stopped, which the next one is not. */
void tit_heap_renew(tit_heap *heap);

/* Readies the next page that will be asked for, unless enough are ready. For threads with nothing better to do. */
bool tit_heap_prepare(tit_heap *heap);

/* From now on this heap gives no more memory, so that whatever its threads do comes to an early end. */
void tit_heap_stop(tit_heap *heap);
bool tit_heap_is_stopped(tit_heap *heap);

/*
 * Makes this thread take its memory from a heap, as one of its workers, or from malloc when heap is null. Returns where
 * it took it from before, which it has to go back to before the heap is closed.
 */
tit_heap_worker *tit_heap_enter(tit_heap *heap, uint32_t worker);
void tit_heap_leave(tit_heap_worker *former);

/*
 * Asks a function of the caller whether to stop. While it runs, this thread has no heap, so that what the function does
 * with this library neither takes memory from here nor leaves any.
 */
bool tit_ask_caller(bool (*cancelled)(void *context), void *context);

/*
 * As malloc, calloc, realloc and free. Any thread of the same heap may give memory back or change its size; one without
 * a heap leaves it until the heap is closed, and one of another heap may not touch it.
 */
void *tit_new(size_t size);

/* As tit_new, for large memory that several threads fill: each has the system clear what it is the first to touch. */
void *tit_new_untouched(size_t size);
void *tit_new_zeroed(size_t count, size_t size);
void *tit_resize(void *memory, size_t size);
void tit_drop(void *memory);

/*
 * Makes room in an array for this many items, by at least half more than it had, and returns it. Null when memory runs
 * out, which leaves the array as it was.
 */
static inline void *tit_grow(void *items, size_t *capacity, size_t need, size_t item_size) {
    if (need <= *capacity && items != NULL) {
        return items;
    }
    size_t larger = *capacity + *capacity / 2U + 64U;
    larger = (larger < need) ? need : larger;
    if (larger > SIZE_MAX / 2U / item_size) {
        return NULL;
    }
    void *grown = tit_resize(items, larger * item_size);
    if (grown != NULL) {
        *capacity = larger;
    }
    return grown;
}

#endif
