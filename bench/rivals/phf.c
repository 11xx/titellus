#include <omp.h>
#include <phf.h>
#include <stdlib.h>

#include "../bench.h"

extern const bench_codec bench_phf;

static const char *version(void) {
    return "fd2dff2";
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    if (picture->width > PHF_MAX_DIM || picture->height > PHF_MAX_DIM ||
        (uint64_t)picture->width * picture->height > PHF_MAX_PIXELS) {
        return BENCH_UNSUPPORTED;
    }
    omp_set_num_threads((int)task->threads);
    phf_encode_options_t options = {PHF_MODE_AUTO, (phf_effort_t)task->level};
    out->data = phf_encode_memory(picture->pixels, picture->width, picture->height, (uint8_t)picture->channels,
                                  &options, &out->size);
    return out->data != NULL ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    phf_info_t info;
    omp_set_num_threads((int)task->threads);
    if (phf_probe_memory(file->data, file->size, &info) != PHF_OK) {
        return BENCH_FAILED;
    }
    out->width = info.width;
    out->height = info.height;
    out->channels = task->picture->channels;
    out->pixels.data = malloc((size_t)info.width * info.height * out->channels);
    if (out->pixels.data == NULL) {
        return BENCH_FAILED;
    }
    int error =
        phf_decode_memory(file->data, file->size, out->pixels.data, info.width, info.height, (uint8_t)out->channels);
    return error == PHF_OK ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_phf = {
    .version = version,
    .revision = 2,
    .write = write_picture,
    .read = read_picture,
};
