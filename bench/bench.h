#ifndef BENCH_BENCH_H
#define BENCH_BENCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "raw.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A codec is one file in rivals/ that defines a bench_codec. An entry of the table in table.c names a codec with a
 * level and a number of threads. Every write, with the read that follows it, has a process of its own, so a codec may
 * leak, keep global state or crash without harm to the others.
 */
typedef enum bench_status {
    BENCH_OK = 0,
    BENCH_FAILED,
    BENCH_UNSUPPORTED, /* the format cannot hold this picture */
} bench_status;

/* Bytes a codec made. They are given back with release, or with free when release is NULL. */
typedef struct bench_bytes {
    uint8_t *data;
    size_t size;
    void (*release)(struct bench_bytes *bytes);
    void *owner;
} bench_bytes;

typedef struct bench_decoded {
    bench_bytes pixels;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
} bench_decoded;

typedef struct bench_task {
    const bench_picture *picture;
    const char *directory; /* empty, in memory and for this process alone; everything a codec writes goes there */
    void *context; /* from the entry */
    int level;
    uint32_t threads; /* what this call may use, counting the thread that makes it */
} bench_task;

/*
 * Both calls are timed as a whole. A writer starts from the RGB or RGBA pixels of the picture, so whatever other
 * layout it needs is made inside the call.
 */
typedef struct bench_codec {
    const char *(*version)(void);
    const char *(*reader)(void); /* the library behind read, with its version, or NULL when it is the codec's own */
    uint32_t revision; /* goes up when the adapter changes what is measured, which retires the results it kept */
    uint32_t write_most; /* threads that the writer can use, 0 without a limit */
    uint32_t read_most;
    bool (*load)(void *context); /* loads a library before the clock starts, without the picture; may be NULL */
    bench_status (*write)(const bench_task *task, bench_bytes *out);
    bench_status (*read)(const bench_task *task, const bench_bytes *file, bench_decoded *out);
} bench_codec;

typedef struct bench_entry {
    const char *name;
    const bench_codec *codec;
    int level;
    uint32_t threads;
    bool slow; /* runs once, and the result is kept for later benches */
    void *context;
    const char *version; /* instead of what the codec says, or NULL */
} bench_entry;

static inline const char *bench_version(const bench_entry *entry) {
    return entry->version != NULL ? entry->version : entry->codec->version();
}

static inline const char *bench_reader(const bench_entry *entry) {
    return entry->codec->reader != NULL ? entry->codec->reader() : "own";
}

static inline uint32_t bench_at_most(uint32_t threads, uint32_t most) {
    return most != 0 && threads > most ? most : threads;
}

extern const bench_entry bench_table[];
extern const size_t bench_table_count;

/* Readers that serve several writers of the same format. The PNG reader is libspng with zlib-ng. */
const char *bench_jxl_reader(void);
const char *bench_png_reader(void);
bench_status bench_read_jxl(const bench_task *task, const bench_bytes *file, bench_decoded *out);
bench_status bench_read_png(const bench_task *task, const bench_bytes *file, bench_decoded *out);

/* A library with bench_write and bench_read inside, opened by the process that needs it. */
extern const bench_codec bench_library_codec;

#ifdef __cplusplus
}
#endif

#endif
