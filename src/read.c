#include "memory.h"
#include "titellus.h"

#include <stdatomic.h>
#include <stdlib.h>

#include <unistd.h>

#include "layout.h"
#include "read_container.h"
#include "read_parts.h"
#include "read_profile.h"

enum {
    MEMORY_LEAST = 1 << 28,
    MEMORY_PER_PIXEL = 64,
    WORK_LEAST = 1 << 24,
    WORK_PER_SAMPLE = 64, /* so many frames of the picture's size, or patches over all of it, may lie on each other */
    WORK_PER_BYTE = 1024,
    ROW_STEP = 16, /* pixels: rows are held as if they were a whole number of these wide */
    HEAP_SHARE = 4, /* one part in so many of the memory for a heap */
    HEAP_PIXELS = 1 << 18, /* so many that memory by the page is worth it */
};

#define HEAP_LEAST ((size_t)1 << 23U)

struct titellus_reader {
    tit_guard guard;
    tit_codestream stream;
    tit_drawing drawing;
    bool may_round;
};

static size_t add_sizes(size_t a, size_t b) {
    return (b > SIZE_MAX - a) ? SIZE_MAX : a + b;
}

static size_t memory_for(const tit_picture_header *h, size_t size) {
    const uint64_t pixels = ((uint64_t)h->width + ROW_STEP - 1U) / ROW_STEP * ROW_STEP * h->height;
    const size_t for_pixels = (pixels > SIZE_MAX / MEMORY_PER_PIXEL) ? SIZE_MAX : (size_t)pixels * MEMORY_PER_PIXEL;
    return add_sizes(add_sizes(MEMORY_LEAST, for_pixels), size);
}

static uint64_t work_for(const tit_drawing *d) {
    const uint64_t samples = (uint64_t)d->picture.width * d->picture.height * tit_plane_count(&d->context.kinds);
    return WORK_LEAST + samples * WORK_PER_SAMPLE + (uint64_t)d->context.size * WORK_PER_BYTE;
}

/* Reads a header and appends its frame. slots holds the frame that is in each slot by then. */
static titellus_status add_frame(tit_drawing *d, uint64_t *at, int32_t *slots) {
    tit_guard *guard = d->context.guard;
    if (d->count == d->capacity) {
        const uint32_t capacity = d->capacity * 2U + 4U;
        tit_read_frame *frames = tit_guard_grow(guard, d->frames, capacity, sizeof *frames);
        if (frames == NULL) {
            return tit_guard_status(guard);
        }
        d->frames = frames;
        d->capacity = capacity;
    }
    tit_read_frame *frame = &d->frames[d->count];
    *frame = (tit_read_frame){0};
    const titellus_status status =
        tit_frame_header_read(guard, &d->picture, d->context.data, d->context.size, at, false, &frame->header);
    if (status != TITELLUS_OK) {
        return status;
    }
    d->count += 1U;
    memcpy(frame->slots, slots, sizeof frame->slots);
    if (frame->header.is_kept) {
        slots[frame->header.slot] = (int32_t)(d->count - 1U);
    }
    return frame->header.supported ? TITELLUS_OK : TITELLUS_UNSUPPORTED;
}

/* It is a picture of its own, of one frame that nothing lies below. Other readers refuse one that gives its place. */
static bool is_preview_sound(const tit_picture_header *picture, const tit_frame_header *f) {
    bool replaces = true;
    for (uint32_t i = 0; f->blends != NULL && i <= picture->extras; ++i) {
        replaces = replaces && f->blends[i].mode == TIT_BLEND_REPLACE;
    }
    return f->type == TIT_FRAME_REGULAR && !f->is_placed && f->slot == 0U && replaces;
}

/* Reads the headers of all frames. in stands behind that of the picture. */
static titellus_status read_frames(tit_drawing *d, tit_in in) {
    if (d->picture.has_profile) {
        const titellus_status status = tit_profile_skip(d->context.guard, &in, NULL);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (!tit_in_align(&in)) {
            return TITELLUS_DAMAGED;
        }
    }
    uint64_t at = (uint64_t)(tit_in_place(&in) - d->context.data);
    int32_t slots[TIT_SLOTS] = {TIT_NO_FRAME, TIT_NO_FRAME, TIT_NO_FRAME, TIT_NO_FRAME};
    if (d->picture.has_preview) {
        tit_frame_header preview;
        const titellus_status status =
            tit_frame_header_read(d->context.guard, &d->picture, d->context.data, d->context.size, &at, true, &preview);
        const bool is_sound = is_preview_sound(&d->picture, &preview);
        tit_frame_header_close(d->context.guard, &preview);
        if (status != TITELLUS_OK || !is_sound) {
            return (status != TITELLUS_OK) ? status : TITELLUS_DAMAGED;
        }
    }
    while (d->count == 0U || !d->frames[d->count - 1U].header.is_last) {
        const titellus_status status = add_frame(d, &at, slots);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    d->is_cut = at > d->context.size;
    return TITELLUS_OK;
}

/* Animations are left to the player of recordings. */
static bool is_supported(const tit_picture_header *h) {
    return h->supported && !h->has_animation;
}

/* Reads the header of the picture. */
static titellus_status open_picture(titellus_reader *r, const uint8_t *file, size_t size, tit_in *in) {
    tit_drawing *d = &r->drawing;
    titellus_status status = tit_codestream_open(&r->guard, file, size, &r->stream);
    if (status != TITELLUS_OK) {
        return status;
    }
    *in = tit_in_open(r->stream.data, r->stream.size);
    status = tit_picture_header_read(in, &d->picture);
    if (status == TITELLUS_CUT_OFF && r->stream.rest == TITELLUS_DAMAGED) {
        status = TITELLUS_DAMAGED; /* the container breaks off for this reason */
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    const tit_picture_header *h = &d->picture;
    d->context = (tit_frame_context){
        .guard = &r->guard,
        .data = r->stream.data,
        .size = r->stream.size,
        .kinds = {.colours = h->colours,
                  .extras = h->extras,
                  .alpha = h->alpha,
                  .depth = h->depth,
                  .extra_depths = h->extra_depths,
                  .extra_is_multiplied = h->extra_is_multiplied},
    };
    return TITELLUS_OK;
}

static void close_parts(titellus_reader *r) {
    tit_drawing *d = &r->drawing;
    tit_heap_worker *former = tit_heap_enter(d->heap, 0U);
    for (uint32_t i = 0; i < d->count; ++i) {
        tit_frame_close(&r->guard, &d->frames[i], tit_plane_count(&d->context.kinds));
    }
    tit_guard_free(&r->guard, d->frames);
    tit_pool_close(d->pool);
    tit_codestream_close(&r->guard, &r->stream);
    tit_heap_leave(former);
    tit_heap_close(d->heap);
}

static size_t memory_to_open(const titellus_options *options, size_t size) {
    return (options != NULL && options->memory != 0U) ? options->memory : add_sizes(MEMORY_LEAST, size);
}

static titellus_info info_of(const tit_picture_header *h) {
    titellus_info info = {
        .has_alpha = h->alpha != TIT_NO_ALPHA,
        .has_other_colours = !h->is_srgb,
        .bits = (h->depth < 8U) ? 8U : h->depth,
        .is_grey = h->colours == 1U,
        .is_multiplied = h->is_multiplied,
        .has_profile = h->has_profile,
        .primaries = h->primaries,
        .transfer = h->transfer,
    };
    tit_output_size(h, &info.width, &info.height);
    return info;
}

titellus_status titellus_read_info(const uint8_t *file, size_t size, titellus_info *info) {
    titellus_reader *r = calloc(1, sizeof *r);
    if (r == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    tit_guard_init(&r->guard, memory_to_open(NULL, size), NULL);
    tit_guard_start(&r->guard, WORK_LEAST + (uint64_t)size * WORK_PER_BYTE);
    tit_in in;
    titellus_status status = open_picture(r, file, size, &in);
    if (status == TITELLUS_OK) {
        const titellus_status frames =
            is_supported(&r->drawing.picture) ? read_frames(&r->drawing, in) : TITELLUS_UNSUPPORTED;
        if (frames == TITELLUS_NO_MEMORY) {
            status = frames;
        } else {
            *info = info_of(&r->drawing.picture);
            info->can_read = r->stream.rest != TITELLUS_DAMAGED &&
                             (frames == TITELLUS_OK || frames == TITELLUS_CUT_OFF); /* the first part may do */
        }
    }
    close_parts(r);
    free(r);
    return status;
}

titellus_status titellus_read_profile(const uint8_t *file, size_t size, uint8_t **profile, size_t *profile_size) {
    titellus_reader *r = calloc(1, sizeof *r);
    if (r == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    tit_guard_init(&r->guard, memory_to_open(NULL, size), NULL);
    tit_guard_start(&r->guard, WORK_LEAST + (uint64_t)size * WORK_PER_BYTE);
    tit_in in;
    uint8_t *found = NULL;
    size_t found_size = 0;
    titellus_status status = open_picture(r, file, size, &in);
    if (status == TITELLUS_OK && r->drawing.picture.has_profile) {
        tit_coded_profile coded = {0};
        status = tit_profile_skip(&r->guard, &in, &coded);
        if (status == TITELLUS_OK) {
            status = tit_profile_decode(&r->guard, &coded, &found, &found_size);
        }
        tit_guard_free(&r->guard, coded.bytes);
    }
    close_parts(r);
    free(r);
    if (status == TITELLUS_OK) {
        *profile = found;
        *profile_size = found_size;
    }
    return status;
}

/* How many threads the caller allows, or as many as there are cores. */
static uint32_t most_threads(uint32_t allowed) {
    if (allowed == 0U) {
        const long cores = sysconf(_SC_NPROCESSORS_ONLN);
        allowed = (cores > 0) ? (uint32_t)cores : 1U;
    }
    return (allowed > TIT_MAX_THREADS) ? TIT_MAX_THREADS : allowed;
}

titellus_status titellus_reader_open(const uint8_t *file, size_t size, const titellus_options *options,
                                     titellus_reader **reader) {
    titellus_reader *r = calloc(1, sizeof *r);
    if (r == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    tit_guard_init(&r->guard, memory_to_open(options, size), options);
    tit_guard_start(&r->guard, WORK_LEAST + (uint64_t)size * WORK_PER_BYTE);
    r->drawing.threads = most_threads((options != NULL) ? options->threads : 0U);
    r->may_round = options != NULL && options->may_round;
    tit_in in;
    titellus_status status = open_picture(r, file, size, &in);
    if (status == TITELLUS_OK && r->stream.rest == TITELLUS_DAMAGED) {
        status = TITELLUS_DAMAGED;
    }
    if (status == TITELLUS_OK) {
        status = is_supported(&r->drawing.picture) ? read_frames(&r->drawing, in) : TITELLUS_UNSUPPORTED;
    }
    if (status != TITELLUS_OK) {
        titellus_reader_close(r);
        return status;
    }
    const size_t plenty = memory_for(&r->drawing.picture, size);
    if (options == NULL || options->memory == 0U) {
        r->guard.memory = plenty;
    }
    r->drawing.is_tight = r->guard.memory < plenty;
    /* A heap keeps what it once had, so what it may take is set aside. */
    const size_t share = r->guard.memory / HEAP_SHARE;
    r->drawing.heap_size = (share < HEAP_LEAST) ? 0U : share;
    r->guard.memory -= r->drawing.heap_size;
    *reader = r;
    return TITELLUS_OK;
}

/* Whether the samples fit the layout as they are, or rounded where the caller allows it. */
static bool holds_picture(const titellus_reader *reader, titellus_layout layout) {
    const tit_picture_header *h = &reader->drawing.picture;
    return (h->colours == 1U || !tit_layout_is_grey(layout)) &&
           (h->depth <= 8U || tit_layout_is_wide(layout) || reader->may_round);
}

titellus_status titellus_reader_read(titellus_reader *reader, titellus_rectangle rectangle, titellus_layout layout,
                                     uint8_t *pixels, size_t stride) {
    tit_drawing *d = &reader->drawing;
    uint32_t width;
    uint32_t height;
    tit_output_size(&d->picture, &width, &height);
    if (!tit_is_layout(layout) || rectangle.width == 0U || rectangle.height == 0U || rectangle.left >= width ||
        rectangle.top >= height || rectangle.width > width - rectangle.left ||
        rectangle.height > height - rectangle.top || stride / tit_layout_bytes(layout) < rectangle.width) {
        return TITELLUS_BAD_ARGUMENT;
    }
    if (!holds_picture(reader, layout)) {
        return TITELLUS_UNSUPPORTED;
    }
    tit_guard_start(&reader->guard, work_for(d));
    const tit_output output = tit_output_open(&d->picture, rectangle, layout, pixels, stride);
    if ((uint64_t)rectangle.width * rectangle.height >= HEAP_PIXELS && d->heap_size > 0U) {
        tit_drawing_open_heap(d);
    }
    tit_heap_worker *former = tit_heap_enter(d->heap, 0U);
    titellus_status status = tit_draw_parts(d, &output);
    if (status == TITELLUS_TOO_LARGE && d->pool != NULL && atomic_load(&reader->guard.is_short)) {
        /* How much several threads need at once is up to chance. One doing the same needs the least. */
        tit_drawing_stop_threads(d);
        tit_guard_start(&reader->guard, work_for(d));
        status = tit_draw_parts(d, &output);
    }
    tit_heap_leave(former);
    return status;
}

void titellus_reader_close(titellus_reader *reader) {
    if (reader != NULL) {
        close_parts(reader);
        free(reader);
    }
}

/* Reads the whole picture and closes the reader. */
static titellus_status finish(titellus_reader *reader, titellus_layout layout, uint8_t *pixels, size_t stride) {
    titellus_rectangle all = {0};
    tit_output_size(&reader->drawing.picture, &all.width, &all.height);
    reader->guard.is_brief = true;
    const titellus_status status = titellus_reader_read(reader, all, layout, pixels, stride);
    titellus_reader_close(reader);
    return status;
}

/* Opens a file that has to be there whole. */
static titellus_status open_whole(const uint8_t *file, size_t size, const titellus_options *options,
                                  titellus_reader **reader) {
    const titellus_status status = titellus_reader_open(file, size, options, reader);
    if (status == TITELLUS_OK && ((*reader)->drawing.is_cut || (*reader)->stream.rest != TITELLUS_OK)) {
        titellus_reader_close(*reader);
        return TITELLUS_CUT_OFF;
    }
    return status;
}

titellus_status titellus_read(const uint8_t *file, size_t size, const titellus_options *options, titellus_layout layout,
                              uint8_t *pixels, size_t stride) {
    titellus_reader *reader;
    const titellus_status status = open_whole(file, size, options, &reader);
    return (status == TITELLUS_OK) ? finish(reader, layout, pixels, stride) : status;
}

/* Memory for pixels. Where it is large it begins with a large page of the system and fills the last one. */
static uint8_t *new_pixels(uint64_t bytes) {
    enum { LARGE_PAGE = 1 << 21 };
    if (bytes > SIZE_MAX / 2U) {
        return NULL;
    }
    if (bytes < LARGE_PAGE) {
        return malloc((size_t)bytes);
    }
    const size_t size = ((size_t)bytes + LARGE_PAGE - 1U) & ~((size_t)LARGE_PAGE - 1U);
    uint8_t *pixels = aligned_alloc(LARGE_PAGE, size);
    if (pixels != NULL) {
        tit_ask_large_pages(pixels, size);
    }
    return pixels;
}

titellus_status titellus_read_new(const uint8_t *file, size_t size, const titellus_options *options,
                                  titellus_layout layout, uint8_t **pixels, titellus_info *info) {
    titellus_reader *reader;
    titellus_status status = tit_is_layout(layout) ? open_whole(file, size, options, &reader) : TITELLUS_BAD_ARGUMENT;
    if (status != TITELLUS_OK) {
        return status;
    }
    titellus_info found = info_of(&reader->drawing.picture);
    found.can_read = true;
    if (!holds_picture(reader, layout)) {
        titellus_reader_close(reader);
        return TITELLUS_UNSUPPORTED;
    }
    const uint64_t stride = (uint64_t)found.width * tit_layout_bytes(layout);
    uint8_t *memory = new_pixels(stride * found.height);
    if (memory == NULL) {
        titellus_reader_close(reader);
        return TITELLUS_NO_MEMORY;
    }
    status = finish(reader, layout, memory, (size_t)stride);
    if (status != TITELLUS_OK) {
        free(memory);
        return status;
    }
    *pixels = memory;
    if (info != NULL) {
        *info = found;
    }
    return TITELLUS_OK;
}
