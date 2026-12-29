#ifndef TIT_WATCHED_H
#define TIT_WATCHED_H

#include <stddef.h>

/*
 * Tools that watch each block for reads and writes beside it need blocks that come from malloc one by one, and have to
 * be told what in a block is not to be used.
 */
#if defined(__SANITIZE_ADDRESS__)
#define TIT_WATCHED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TIT_WATCHED 1
#endif
#endif
#ifndef TIT_WATCHED
#define TIT_WATCHED 0
#endif

#if TIT_WATCHED
#include <sanitizer/asan_interface.h>
#endif

/* Until the block is freed, using these bytes at its end is a fault that such a tool reports. */
static inline void tit_forbid(const void *memory, size_t size) {
#if TIT_WATCHED
    ASAN_POISON_MEMORY_REGION(memory, size);
#else
    (void)memory;
    (void)size;
#endif
}

#endif
