#include "restore.h"

#include <stdlib.h>
#include <string.h>

#include "brotli_read.h"
#include "frame_read.h"
#include "read_container.h"
#include "read_header.h"
#include "recipe.h"
#include "status.h"

enum {
    BOX_HEADER = 8,
    LARGE_BOX_HEADER = 16,
    EXIF_OFFSET = 4, /* bytes in front of the Exif data in its box */
    MOST_SEGMENT = 1 << 16,
};

/* The boxes beside the codestream that matter, of which the first of each kind counts. */
typedef struct boxes {
    tij_bytes recipe;
    tij_bytes exif;
    tij_bytes xmp;
    bool is_exif_packed;
    bool is_xmp_packed;
} boxes;

static uint64_t read_big(const uint8_t *p, uint32_t bytes) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
        value = value << 8U | p[i];
    }
    return value;
}

static void keep_first(tij_bytes *to, const uint8_t *data, size_t size) {
    if (to->data == NULL) {
        *to = (tij_bytes){.data = data, .size = size};
    }
}

/* Goes through the boxes of a file that is known to be sound. */
static boxes find_boxes(const uint8_t *file, size_t size) {
    boxes b = {0};
    if (size < BOX_HEADER || file[0] != 0U) { /* a codestream without any */
        return b;
    }
    for (size_t at = 0; size - at >= BOX_HEADER;) {
        const uint8_t *type = file + at + 4U;
        uint64_t whole = read_big(file + at, 4U);
        size_t front = BOX_HEADER;
        if (whole == 1U && size - at >= LARGE_BOX_HEADER) {
            whole = read_big(file + at + BOX_HEADER, 8U);
            front = LARGE_BOX_HEADER;
        }
        whole = (whole == 0U) ? size - at : whole;
        if (whole < front || whole > size - at) {
            break;
        }
        const uint8_t *content = file + at + front;
        size_t length = (size_t)whole - front;
        const bool is_packed = memcmp(type, "brob", 4) == 0 && length >= 4U;
        if (is_packed) {
            type = content;
            content += 4U;
            length -= 4U;
        }
        if (memcmp(type, "jbrd", 4) == 0 && !is_packed) {
            keep_first(&b.recipe, content, length);
        } else if (memcmp(type, "Exif", 4) == 0) {
            b.is_exif_packed = (b.exif.data == NULL) ? is_packed : b.is_exif_packed;
            keep_first(&b.exif, content, length);
        } else if (memcmp(type, "xml ", 4) == 0) {
            b.is_xmp_packed = (b.xmp.data == NULL) ? is_packed : b.is_xmp_packed;
            keep_first(&b.xmp, content, length);
        }
        at += (size_t)whole;
    }
    return b;
}

static bool waits_for(const tij_jpeg *j, tij_app_kind kind) {
    for (uint32_t i = 0; i < j->apps.count; ++i) {
        if (j->apps.items[i].kind == kind) {
            return true;
        }
    }
    return false;
}

/* Puts what a box holds into the segment that waits for it, if one does. */
static titellus_status place_box(tit_guard *guard, const tij_jpeg *j, tij_recipe_store *store, tij_app_kind kind,
                                 tij_bytes box, bool is_packed) {
    if (!waits_for(j, kind)) {
        return TITELLUS_OK;
    }
    if (box.data == NULL) {
        return TITELLUS_DAMAGED;
    }
    uint8_t *unpacked = NULL;
    if (is_packed) {
        const titellus_status status =
            tij_brotli_read(guard, box.data, box.size, MOST_SEGMENT + EXIF_OFFSET, &unpacked, &box.size);
        if (status != TITELLUS_OK) {
            return status;
        }
        box.data = unpacked;
    }
    const size_t skipped = (kind == TIJ_APP_EXIF) ? EXIF_OFFSET : 0U;
    const bool ok = box.size >= skipped && tij_recipe_place(j, store, kind, box.data + skipped, box.size - skipped);
    tit_guard_free(guard, unpacked);
    return ok ? TITELLUS_OK : TITELLUS_DAMAGED;
}

/* Reads all parts of the JPEG. */
static titellus_status read_parts(tit_guard *guard, tit_pool *pool, const tit_codestream *stream, const boxes *b,
                                  tij_jpeg *jpeg, tij_recipe_store *store) {
    titellus_status status = tij_recipe_read(guard, b->recipe.data, b->recipe.size, jpeg, store);
    if (status == TITELLUS_OK) {
        status = place_box(guard, jpeg, store, TIJ_APP_EXIF, b->exif, b->is_exif_packed);
    }
    if (status == TITELLUS_OK) {
        status = place_box(guard, jpeg, store, TIJ_APP_XMP, b->xmp, b->is_xmp_packed);
    }
    uint8_t *profile = NULL;
    size_t profile_size = 0;
    if (status == TITELLUS_OK) {
        status = tij_frame_read(guard, pool, stream->data, stream->size, jpeg, &profile, &profile_size);
    }
    if (status == TITELLUS_OK && waits_for(jpeg, TIJ_APP_PROFILE) &&
        (profile == NULL || !tij_recipe_place(jpeg, store, TIJ_APP_PROFILE, profile, profile_size))) {
        status = TITELLUS_DAMAGED;
    }
    tit_guard_free(guard, profile);
    return status;
}

titellus_jpeg_status tij_restore(const uint8_t *file, size_t size, const titellus_jpeg_options *options,
                                 const tij_sink *sink) {
    const titellus_options usual = tij_usual_options(options);
    tit_guard guard;
    tit_guard_init(&guard, tij_memory_for(options, 0U, 0U), &usual);
    if (options == NULL || options->memory == 0U) {
        guard.memory += size; /* a codestream in parts is put together */
    }
    tit_guard_start(&guard, UINT64_MAX);
    tit_codestream stream;
    titellus_status status = tit_codestream_open(&guard, file, size, &stream);
    if (status == TITELLUS_OK) {
        status = stream.rest;
    }
    const boxes b = (status == TITELLUS_OK) ? find_boxes(file, size) : (boxes){0};
    if (status == TITELLUS_OK && b.recipe.data == NULL) {
        tit_codestream_close(&guard, &stream);
        return TITELLUS_JPEG_NO_ORIGINAL;
    }
    tit_pool *pool = NULL;
    if (status == TITELLUS_OK) {
        tit_in in = tit_in_open(stream.data, stream.size);
        tit_picture_header picture;
        status = tit_picture_header_read(&in, &picture);
        if (status == TITELLUS_OK) {
            guard.memory = tij_memory_for(options, picture.width, picture.height) +
                           ((options == NULL || options->memory == 0U) ? size : 0U);
            pool = tit_pool_open(tij_threads_for(options, picture.width, picture.height), 4U, NULL);
            status = (pool == NULL) ? TITELLUS_NO_MEMORY : TITELLUS_OK;
        }
    }
    if (status == TITELLUS_OK) {
        tij_jpeg jpeg;
        tij_recipe_store store;
        status = read_parts(&guard, pool, &stream, &b, &jpeg, &store);
        if (status == TITELLUS_OK) {
            status = tij_jpeg_build(&guard, &jpeg, sink);
        }
        tij_jpeg_close(&guard, &jpeg);
        tij_recipe_store_close(&guard, &store);
    }
    if (pool != NULL) {
        tit_pool_close(pool);
    }
    tit_codestream_close(&guard, &stream);
    return tij_status_from(status, TITELLUS_JPEG_NOT_JXL);
}

/* A file that grows. */
typedef struct collected {
    uint8_t *data;
    size_t size;
    size_t room;
} collected;

static bool collect(void *context, const uint8_t *data, size_t size) {
    collected *c = context;
    if (size > c->room - c->size) {
        const size_t room = c->room + c->room / 2U + size;
        uint8_t *grown = realloc(c->data, room);
        if (grown == NULL) {
            return false;
        }
        c->data = grown;
        c->room = room;
    }
    memcpy(c->data + c->size, data, size);
    c->size += size;
    return true;
}

titellus_jpeg_status titellus_jpeg_restore(const uint8_t *file, size_t size, const titellus_jpeg_options *options,
                                           uint8_t **jpeg, size_t *jpeg_size) {
    collected c = {.room = size + size / 2U + MOST_SEGMENT};
    c.data = malloc(c.room);
    if (c.data == NULL) {
        return TITELLUS_JPEG_NO_MEMORY;
    }
    const tij_sink sink = {.take = collect, .context = &c};
    const titellus_jpeg_status status = tij_restore(file, size, options, &sink);
    if (status != TITELLUS_JPEG_OK) {
        free(c.data);
        return (status == TITELLUS_JPEG_NOT_EXACT) ? TITELLUS_JPEG_NO_MEMORY : status;
    }
    *jpeg = c.data;
    *jpeg_size = c.size;
    return TITELLUS_JPEG_OK;
}
