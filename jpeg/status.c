#include "status.h"

#include <stdlib.h>
#include <unistd.h>

#include "pool.h"

enum {
    MEMORY_LEAST = 1 << 28,
    MEMORY_PER_PIXEL = 64,
    PIXELS_PER_THREAD = 1 << 19, /* below which another one does not pay */
};

const char *titellus_jpeg_status_text(titellus_jpeg_status status) {
    switch (status) {
    case TITELLUS_JPEG_OK:
        return "No error.";
    case TITELLUS_JPEG_NO_MEMORY:
        return "There is not enough memory.";
    case TITELLUS_JPEG_TOO_LARGE:
        return "The picture is too large, or needs more memory than allowed.";
    case TITELLUS_JPEG_CANCELLED:
        return "The work was cancelled.";
    case TITELLUS_JPEG_NOT_JPEG:
        return "This is not a JPEG file.";
    case TITELLUS_JPEG_NOT_JXL:
        return "This is not a JPEG XL file.";
    case TITELLUS_JPEG_NO_ORIGINAL:
        return "The file does not hold a JPEG file.";
    case TITELLUS_JPEG_CUT_OFF:
        return "The file ends too early.";
    case TITELLUS_JPEG_DAMAGED:
        return "The file is damaged.";
    case TITELLUS_JPEG_UNSUPPORTED:
        return "The file is of a kind that is not supported.";
    case TITELLUS_JPEG_NOT_EXACT:
        return "The JPEG file could not be made again exactly.";
    }
    return "Unknown status.";
}

titellus_jpeg_status tij_status_from(titellus_status status, titellus_jpeg_status not_of_kind) {
    switch (status) {
    case TITELLUS_OK:
        return TITELLUS_JPEG_OK;
    case TITELLUS_NO_MEMORY:
        return TITELLUS_JPEG_NO_MEMORY;
    case TITELLUS_TOO_LARGE:
        return TITELLUS_JPEG_TOO_LARGE;
    case TITELLUS_CANCELLED:
        return TITELLUS_JPEG_CANCELLED;
    case TITELLUS_NOT_JXL:
        return not_of_kind;
    case TITELLUS_CUT_OFF:
        return TITELLUS_JPEG_CUT_OFF;
    case TITELLUS_UNSUPPORTED:
        return TITELLUS_JPEG_UNSUPPORTED;
    case TITELLUS_SINK_FAILED:
        return TITELLUS_JPEG_NOT_EXACT;
    case TITELLUS_BAD_ARGUMENT:
    case TITELLUS_SOURCE_FAILED:
    case TITELLUS_DAMAGED:
        break;
    }
    return TITELLUS_JPEG_DAMAGED;
}

titellus_options tij_usual_options(const titellus_jpeg_options *options) {
    titellus_options usual = {0};
    if (options != NULL) {
        usual.threads = options->threads;
        usual.cancelled = options->cancelled;
        usual.cancel_context = options->cancel_context;
        usual.memory = options->memory;
    }
    return usual;
}

size_t tij_memory_for(const titellus_jpeg_options *options, uint32_t width, uint32_t height) {
    if (options != NULL && options->memory != 0U) {
        return options->memory;
    }
    const uint64_t memory = MEMORY_LEAST + (uint64_t)width * height * MEMORY_PER_PIXEL;
    return (memory > SIZE_MAX / 2U) ? SIZE_MAX / 2U : (size_t)memory;
}

uint32_t tij_threads_for(const titellus_jpeg_options *options, uint32_t width, uint32_t height) {
    uint32_t threads = (options != NULL) ? options->threads : 0U;
    if (threads == 0U) {
        const long cores = sysconf(_SC_NPROCESSORS_ONLN);
        const uint64_t enough = (uint64_t)width * height / PIXELS_PER_THREAD + 1U;
        threads = (cores > 0) ? (uint32_t)cores : 1U;
        threads = (enough < threads) ? (uint32_t)enough : threads;
    }
    return (threads > TIT_MAX_THREADS) ? TIT_MAX_THREADS : threads;
}

void titellus_jpeg_free(void *memory) {
    free(memory);
}
