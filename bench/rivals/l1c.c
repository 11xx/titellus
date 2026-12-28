#include <stdio.h>

#include "shm.h"

#include <l1c-avx2.c>

extern const bench_codec bench_l1c;

static const char *version(void) {
    return "449c117";
}

static bool save_picture(const char *path, const bench_picture *picture) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return false;
    }
    fprintf(file, "P6\n%u %u\n255\n", picture->width, picture->height);
    bool ok = fwrite(picture->pixels, 1, picture->size, file) == picture->size;
    return fclose(file) == 0 && ok;
}

static int run(const bench_task *task, const char *from, const char *to) {
    char program[] = "l1c";
    char source[SHM_PATH_SIZE];
    char target[SHM_PATH_SIZE];
    char effort[16];
    shm_path(source, task, from);
    shm_path(target, task, to);
    snprintf(effort, sizeof effort, "%d", task->level);
    char *arguments[] = {program, source, target, effort, NULL};
    /* The codec is made for one call in a process: its table of 64 moments is never emptied. */
    prof_count = 0;
    return codec_l1_avx2(4, arguments);
}

/* The codec reads and writes files, so saving the picture as one is part of its time. */
static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    char path[SHM_PATH_SIZE];
    if (task->picture->channels != 3) {
        return BENCH_UNSUPPORTED;
    }
    shm_path(path, task, "in");
    if (!save_picture(path, task->picture) || run(task, "in", "out") != 0) {
        return BENCH_FAILED;
    }
    shm_path(path, task, "out");
    return shm_map(path, out);
}

/* The pixels stay where the codec wrote them, behind the header of its file. */
static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)file;
    char path[SHM_PATH_SIZE];
    bench_bytes ppm = {0};
    shm_path(path, task, "back");
    if (run(task, "out", "back") != 0 || shm_map(path, &ppm) != BENCH_OK) {
        return BENCH_FAILED;
    }
    int header = 0;
    if (sscanf((const char *)ppm.data, "P6 %u %u 255%n", &out->width, &out->height, &header) != 2 || header == 0 ||
        ppm.size != (size_t)out->width * out->height * 3 + (size_t)header + 1) {
        shm_release(&ppm);
        return BENCH_FAILED;
    }
    out->channels = 3;
    out->pixels = ppm;
    out->pixels.data += header + 1;
    out->pixels.size -= (size_t)header + 1;
    return BENCH_OK;
}

const bench_codec bench_l1c = {
    .version = version,
    .revision = 2,
    .write = write_picture,
    .read = read_picture,
};
