#include "titellus-jpeg.h"

#include <stdlib.h>
#include <string.h>

#include "brotli_write.h"
#include "frame_write.h"
#include "jpeg_parse.h"
#include "memory.h"
#include "profile.h"
#include "recipe.h"
#include "restore.h"
#include "status.h"

enum {
    BOX_HEADER = 8,
    LARGE_BOX_HEADER = 16,
    MOST_SIDE = 65535,
    LEVEL5_MOST_PIXELS = 1 << 28,
};

/* What stands outside of the codestream. */
typedef struct surroundings {
    tij_about about;
    uint8_t *profile; /* put together from its segments */
    tij_bytes exif;
    tij_bytes xmp;
} surroundings;

static uint32_t read_number(const uint8_t *p, uint32_t bytes, bool is_little) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
        value = value << 8U | p[is_little ? bytes - 1U - i : i];
    }
    return value;
}

/* Finds how a picture has to be turned in the first directory of its Exif data; 1 when that is not said. */
static uint32_t read_orientation(tij_bytes exif) {
    enum { FRONT = 8, ENTRY = 12, ORIENTATION = 0x0112, KIND_SHORT = 3 };
    if (exif.size < FRONT || (memcmp(exif.data, "II*\0", 4) != 0 && memcmp(exif.data, "MM\0*", 4) != 0)) {
        return 1U;
    }
    const bool is_little = exif.data[0] == 'I';
    const size_t at = read_number(exif.data + 4, 4U, is_little);
    if (at > exif.size - 2U) {
        return 1U;
    }
    const uint32_t entries = read_number(exif.data + at, 2U, is_little);
    for (uint32_t i = 0; i < entries && exif.size - at - 2U >= ((size_t)i + 1U) * ENTRY; ++i) {
        const uint8_t *e = exif.data + at + 2U + (size_t)i * ENTRY;
        if (read_number(e, 2U, is_little) == ORIENTATION && read_number(e + 2, 2U, is_little) == KIND_SHORT) {
            const uint32_t value = read_number(e + 8, 2U, is_little);
            return (value >= 1U && value <= 8U) ? value : 1U;
        }
    }
    return 1U;
}

static bool begins_with(tij_bytes segment, uint32_t marker, const uint8_t *name, size_t size) {
    return segment.size >= 3U + size && segment.data[0] == marker && memcmp(segment.data + 3, name, size) == 0;
}

/* Whether a profile is one that readers can be expected to take, for a picture with these components. */
static bool is_profile_sound(const uint8_t *p, size_t size, uint32_t components) {
    return size > TIJ_PROFILE_HEADER && size <= TIJ_PROFILE_MOST && read_number(p, 4U, false) == size &&
           memcmp(p + 36, "acsp", 4) == 0 && memcmp(p + 16, (components == 1U) ? "GRAY" : "RGB ", 4) == 0;
}

/*
 * Puts the parts of a colour profile together. When they are not all there in their order, they stay plain segments, and
 * the picture is shown as sRGB.
 */
static titellus_status find_profile(tit_guard *guard, tij_jpeg *j, surroundings *s) {
    uint32_t parts = 0;
    size_t size = 0;
    for (uint32_t i = 0; i < j->apps.count; ++i) {
        const tij_bytes b = j->apps.items[i].bytes;
        if (b.size < TIJ_PROFILE_FRONT || !begins_with(b, TIJ_APP + 2, tij_profile_name, sizeof tij_profile_name)) {
            continue;
        }
        parts += 1U;
        if (b.data[15] != (parts & 255U)) {
            return TITELLUS_OK;
        }
        size += b.size - TIJ_PROFILE_FRONT;
    }
    if (parts == 0U || parts > 255U) {
        return TITELLUS_OK;
    }
    s->profile = tit_guard_alloc(guard, size + 1U, 1U);
    if (s->profile == NULL) {
        return tit_guard_status(guard);
    }
    size_t at = 0;
    for (uint32_t pass = 0; pass < 2U; ++pass) {
        for (uint32_t i = 0; i < j->apps.count; ++i) {
            tij_segment *segment = &j->apps.items[i];
            const tij_bytes b = segment->bytes;
            if (b.size < TIJ_PROFILE_FRONT || !begins_with(b, TIJ_APP + 2, tij_profile_name, sizeof tij_profile_name)) {
                continue;
            }
            if (pass == 1U) {
                segment->kind = TIJ_APP_PROFILE;
                continue;
            }
            if (b.data[16] != parts) {
                return TITELLUS_OK;
            }
            memcpy(s->profile + at, b.data + TIJ_PROFILE_FRONT, b.size - TIJ_PROFILE_FRONT);
            at += b.size - TIJ_PROFILE_FRONT;
        }
        if (pass == 0U && !is_profile_sound(s->profile, size, j->component_count)) {
            return TITELLUS_OK;
        }
    }
    s->about.profile = (tij_bytes){.data = s->profile, .size = size};
    return TITELLUS_OK;
}

/* Finds what has a box of its own. */
static titellus_status find_surroundings(tit_guard *guard, tij_jpeg *j, surroundings *s) {
    *s = (surroundings){.about.orientation = 1U};
    for (uint32_t i = 0; i < j->apps.count; ++i) {
        tij_segment *segment = &j->apps.items[i];
        const tij_bytes b = segment->bytes;
        if (s->exif.data == NULL && begins_with(b, TIJ_APP + 1, tij_exif_name, sizeof tij_exif_name)) {
            s->exif = (tij_bytes){.data = b.data + TIJ_EXIF_FRONT, .size = b.size - TIJ_EXIF_FRONT};
            segment->kind = TIJ_APP_EXIF;
        } else if (s->xmp.data == NULL && begins_with(b, TIJ_APP + 1, tij_xmp_name, sizeof tij_xmp_name)) {
            s->xmp = (tij_bytes){.data = b.data + TIJ_XMP_FRONT, .size = b.size - TIJ_XMP_FRONT};
            segment->kind = TIJ_APP_XMP;
        }
    }
    s->about.orientation = read_orientation(s->exif);
    return find_profile(guard, j, s);
}

/* Appends the front of a box whose content has this size. */
static void put_box(tit_bits *out, const char *type, uint64_t size) {
    const bool is_large = size + BOX_HEADER > UINT32_MAX;
    const uint64_t whole = size + (is_large ? LARGE_BOX_HEADER : BOX_HEADER);
    uint8_t *to = out->data + out->len;
    for (uint32_t i = 0; i < 4U; ++i) {
        to[i] = (uint8_t)((is_large ? 1U : whole) >> (24U - 8U * i));
        to[4U + i] = (uint8_t)type[i];
    }
    for (uint32_t i = 0; is_large && i < 8U; ++i) {
        to[8U + i] = (uint8_t)(whole >> (56U - 8U * i));
    }
    out->len += is_large ? LARGE_BOX_HEADER : BOX_HEADER;
}

static void put_bytes(tit_bits *out, const void *data, size_t size) {
    memcpy(out->data + out->len, data, size);
    out->len += size;
}

/* Appends a box with this in it, behind a front of its own; packed when that is smaller. */
static bool put_note(tit_bits *out, const char *type, size_t front, tij_bytes note) {
    enum { TYPE = 4 };
    tit_bits plain = {0};
    tit_bits packed = {0};
    bool ok = tit_bits_reserve(&plain, front + note.size + 1U);
    if (ok) {
        memset(plain.data, 0, front);
        plain.len = front;
        put_bytes(&plain, note.data, note.size);
        ok = tij_brotli_write(plain.data, plain.len, &packed) &&
             tit_bits_reserve(out, plain.len + 2U * LARGE_BOX_HEADER);
    }
    if (ok && packed.len + TYPE < plain.len) {
        put_box(out, "brob", TYPE + packed.len);
        put_bytes(out, type, TYPE);
        put_bytes(out, packed.data, packed.len);
    } else if (ok) {
        put_box(out, type, plain.len);
        put_bytes(out, plain.data, plain.len);
    }
    tit_drop(plain.data);
    tit_drop(packed.data);
    return ok;
}

/* Appends all that stands in front of the codestream. */
static bool put_front(const tij_jpeg *j, const surroundings *s, uint64_t codestream, tit_bits *out) {
    enum { EXIF_OFFSET = 4 };
    static const uint8_t start[] = {0U, 0U, 0U, 12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U};
    static const uint8_t brand[] = {'j', 'x', 'l', ' ', 0U, 0U, 0U, 0U, 'j', 'x', 'l', ' '};
    static const uint8_t level = 10;
    tit_bits recipe = {0};
    bool ok = tij_recipe_write(j, &recipe) &&
              tit_bits_reserve(out, 4U * LARGE_BOX_HEADER + sizeof start + sizeof brand + recipe.len);
    if (ok) {
        put_bytes(out, start, sizeof start);
        put_box(out, "ftyp", sizeof brand);
        put_bytes(out, brand, sizeof brand);
        if ((uint64_t)j->width * j->height > LEVEL5_MOST_PIXELS) {
            put_box(out, "jxll", 1U);
            put_bytes(out, &level, 1U);
        }
        put_box(out, "jbrd", recipe.len);
        put_bytes(out, recipe.data, recipe.len);
    }
    tit_drop(recipe.data);
    ok = ok && (s->exif.data == NULL || put_note(out, "Exif", EXIF_OFFSET, s->exif));
    ok = ok && (s->xmp.data == NULL || put_note(out, "xml ", 0U, s->xmp)) && tit_bits_reserve(out, LARGE_BOX_HEADER);
    if (ok) {
        put_box(out, "jxlc", codestream);
    }
    return ok;
}

/* Makes the file, in memory from malloc. */
static titellus_status make_file(tij_jpeg *jpeg, const surroundings *s, const titellus_jpeg_options *options,
                                 uint8_t **file, size_t *size) {
    enum { AT_FIRST = 4 };
    tit_pool *pool = tit_pool_open(tij_threads_for(options, jpeg->width, jpeg->height), AT_FIRST, NULL);
    if (pool == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    if (options != NULL) {
        tit_pool_watch(pool, options->cancelled, options->cancel_context);
    }
    tit_file codestream = {0};
    tit_file whole = {0};
    tit_bits front = {0};
    titellus_status status = tij_frame_write(pool, jpeg, &s->about, &codestream);
    if (status == TITELLUS_OK &&
        (!put_front(jpeg, s, tit_file_size(&codestream), &front) || !tit_add_bits(&whole, &front) ||
         !tit_add_parts(&whole, codestream.parts, codestream.count))) {
        status = TITELLUS_NO_MEMORY;
    }
    uint8_t *joined = (status == TITELLUS_OK) ? tit_join_file(pool, &whole, size) : NULL;
    status = (status == TITELLUS_OK && joined == NULL) ? TITELLUS_NO_MEMORY : status;
    if (tit_pool_is_stopped(pool)) {
        status = TITELLUS_CANCELLED;
    }
    tit_pool_close(pool); /* and with it all other memory */
    if (status != TITELLUS_OK) {
        free(joined);
        return status;
    }
    *file = joined;
    return TITELLUS_OK;
}

/* Compares what a JPEG is made of again with what it was. */
typedef struct comparison {
    const uint8_t *data;
    size_t left;
} comparison;

static bool compare(void *context, const uint8_t *data, size_t size) {
    comparison *c = context;
    if (size > c->left || memcmp(c->data, data, size) != 0) {
        return false;
    }
    c->data += size;
    c->left -= size;
    return true;
}

titellus_jpeg_status titellus_jpeg_write(const uint8_t *jpeg, size_t size, const titellus_jpeg_options *options,
                                         uint8_t **file, size_t *file_size) {
    const titellus_options usual = tij_usual_options(options);
    uint32_t width = 0;
    uint32_t height = 0;
    tij_jpeg_find_size(jpeg, size, &width, &height);
    tit_guard guard;
    tit_guard_init(&guard, tij_memory_for(options, width, height), &usual);
    tit_guard_start(&guard, UINT64_MAX);
    tij_jpeg parts;
    surroundings around = {0};
    uint8_t *made = NULL;
    size_t made_size = 0;
    titellus_status status = tij_jpeg_parse(&guard, jpeg, size, &parts);
    if (status == TITELLUS_OK) {
        status = find_surroundings(&guard, &parts, &around);
    }
    if (status == TITELLUS_OK) {
        status = make_file(&parts, &around, options, &made, &made_size);
    }
    tij_jpeg_close(&guard, &parts);
    tit_guard_free(&guard, around.profile);
    if (status != TITELLUS_OK) {
        return tij_status_from(status, TITELLUS_JPEG_NOT_JPEG);
    }
    if (options == NULL || !options->skip_check) {
        comparison c = {.data = jpeg, .left = size};
        const tij_sink sink = {.take = compare, .context = &c};
        const titellus_jpeg_status restored = tij_restore(made, made_size, options, &sink);
        if (restored != TITELLUS_JPEG_OK || c.left > 0U) {
            free(made);
            const bool is_told = restored == TITELLUS_JPEG_NO_MEMORY || restored == TITELLUS_JPEG_TOO_LARGE ||
                                 restored == TITELLUS_JPEG_CANCELLED;
            return is_told ? restored : TITELLUS_JPEG_NOT_EXACT;
        }
    }
    *file = made;
    *file_size = made_size;
    return TITELLUS_JPEG_OK;
}
