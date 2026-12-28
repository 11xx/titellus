#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bench.h"

typedef int (*write_function)(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t channels,
                              uint32_t threads, uint8_t **out, size_t *out_len);
typedef int (*read_function)(const uint8_t *data, size_t len, uint32_t threads, uint8_t **pixels, uint32_t *width,
                             uint32_t *height, uint32_t *channels);

static write_function library_write;
static read_function library_read;

static const char *version(void) {
    return "library";
}

static bool find(void *library, const char *name, void *out, size_t size) {
    void *symbol = dlsym(library, name);
    memcpy(out, &symbol, size);
    return symbol != NULL;
}

static bool load(void *path) {
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (library == NULL || !find(library, "bench_write", &library_write, sizeof library_write) ||
        !find(library, "bench_read", &library_read, sizeof library_read)) {
        fprintf(stderr, "bench: %s\n", dlerror());
        return false;
    }
    return true;
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    int error = library_write(picture->pixels, picture->width, picture->height, picture->channels, task->threads,
                              &out->data, &out->size);
    return error == 0 ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    int error = library_read(file->data, file->size, task->threads, &out->pixels.data, &out->width, &out->height,
                             &out->channels);
    return error == 0 ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_library_codec = {
    .version = version,
    .revision = 1,
    .load = load,
    .write = write_picture,
    .read = read_picture,
};
