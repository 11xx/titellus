#ifndef TIT_READ_GUARD_H
#define TIT_READ_GUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "titellus.h"

/*
 * What one reading may cost. A file says how much memory and work it wants, a hostile one says so in a few bytes, so
 * every request goes through here first. All threads of a reading share one guard.
 */
typedef struct tit_guard {
    _Atomic size_t used; /* bytes lent out */
    size_t memory; /* bytes that may be lent out at once */
    _Atomic bool is_short; /* some were refused for that reason */
    bool is_brief; /* what is lent all goes back before the threads leave their heap, so it can come from there */
    _Atomic int64_t work; /* samples that may still be touched */
    _Atomic int failure; /* the first titellus_status that ended the reading */
    bool (*cancelled)(void *context);
    void *cancel_context;
} tit_guard;

void tit_guard_init(tit_guard *guard, size_t memory, const titellus_options *options);

/* Sets how many samples may be touched from here on, and forgets earlier failures. */
void tit_guard_start(tit_guard *guard, uint64_t work);

/* Memory that is aligned to 64 bytes; null after a failure has been noted. Its content is undefined, or zero. */
void *tit_guard_alloc(tit_guard *guard, size_t count, size_t size);
void *tit_guard_calloc(tit_guard *guard, size_t count, size_t size);

/* The same for large memory that the piece of work which asked for it gives back before it ends; see memory.h. */
void *tit_guard_alloc_briefly(tit_guard *guard, size_t count, size_t size);

/* The same as tit_guard_alloc for large memory that several threads fill; see memory.h. */
void *tit_guard_alloc_untouched(tit_guard *guard, size_t count, size_t size);

/* Room for at least this many items, with what is there kept; null leaves the old memory as it was. */
void *tit_guard_grow(tit_guard *guard, void *old, size_t count, size_t size);

/* Null is allowed. */
void tit_guard_free(tit_guard *guard, void *memory);

/* False when the work is used up or the caller has cancelled, which is noted. */
bool tit_guard_spend(tit_guard *guard, uint64_t samples);

/* Notes a failure unless there is one already, and returns the one that counts. */
titellus_status tit_guard_fail(tit_guard *guard, titellus_status status);
titellus_status tit_guard_status(tit_guard *guard);

#endif
