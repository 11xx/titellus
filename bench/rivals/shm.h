#ifndef BENCH_RIVALS_SHM_H
#define BENCH_RIVALS_SHM_H

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../bench.h"

/* Files in memory, in the directory of the process, for codecs that only read and write files. */
enum {
    SHM_PATH_SIZE = 256,
};

static inline void shm_path(char *path, const bench_task *task, const char *what) {
    snprintf(path, SHM_PATH_SIZE, "%s/%s", task->directory, what);
}

/* The owner is the start of the mapping, which the data may lie behind. */
static inline void shm_release(bench_bytes *bytes) {
    munmap(bytes->owner, (size_t)(bytes->data - (uint8_t *)bytes->owner) + bytes->size);
}

/* The bytes of a file without a copy. */
static inline bench_status shm_map(const char *path, bench_bytes *out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat info;
    if (fd < 0) {
        return BENCH_FAILED;
    }
    if (fstat(fd, &info) != 0 || info.st_size <= 0) {
        close(fd);
        return BENCH_FAILED;
    }
    void *data = mmap(NULL, (size_t)info.st_size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    if (data == MAP_FAILED) {
        return BENCH_FAILED;
    }
    *out = (bench_bytes){(uint8_t *)data, (size_t)info.st_size, shm_release, data};
    return BENCH_OK;
}

#endif
