#include "frame.h"

#include <stdlib.h>

#include "memory.h"

enum {
    LEVEL5_MAX_DIM = 262144, /* of a frame, shown or not */
    LEVEL5_MAX_PIXELS = 268435456, /* of all frames */
    FRONT_BYTES = 160,
    SECTION_BYTES = 4, /* at most, of an entry in the table */
    LF_GROUP_GROUPS = 8, /* groups along the side of a group of the lowest frequencies, which are empty here */
    QUANT_TABLES = 17,
    JOIN_BYTES = 1 << 19,
};

static const tit_u32 size_field = {.offset = {1U, 1U, 1U, 1U}, .bits = {9U, 13U, 18U, 30U}};
static const tit_u32 crop_field = {.offset = {0U, 256U, 2304U, 18688U}, .bits = {8U, 11U, 14U, 30U}};
static const tit_u32 section_field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};

static uint32_t divide_up(uint32_t v, uint32_t by) {
    return v / by + ((v % by != 0U) ? 1U : 0U);
}

uint32_t tit_frame_group_count(const tit_frame *frame) {
    return divide_up(frame->width, frame->group_dim) * divide_up(frame->height, frame->group_dim);
}

static uint32_t lf_group_count(const tit_frame *frame) {
    const uint32_t dim = frame->group_dim * LF_GROUP_GROUPS;
    return divide_up(frame->width, dim) * divide_up(frame->height, dim);
}

uint64_t tit_section_count(uint32_t width, uint32_t height, uint32_t group_dim) {
    const uint32_t lf_dim = group_dim * LF_GROUP_GROUPS;
    const uint64_t groups = (uint64_t)divide_up(width, group_dim) * divide_up(height, group_dim);
    const uint64_t lf_groups = (uint64_t)divide_up(width, lf_dim) * divide_up(height, lf_dim);
    return (groups == 1U) ? 1U : groups + lf_groups + 2U; /* the shared one, and an empty one */
}

uint32_t tit_frame_stream(const tit_frame *frame, uint32_t group) {
    return 1U + 3U * lf_group_count(frame) + QUANT_TABLES + group;
}

/* Level 10 has to be announced, and only a container can. Its last box runs to the end of the file. */
static void put_container(tit_bits *out) {
    static const uint8_t container[] = {
        0U,  0U,  0U,  12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U, 0U,  0U,  0U,  20U, 'f',
        't', 'y', 'p', 'j', 'x', 'l', ' ', 0U,  0U,  0U,  0U,    'j', 'x', 'l', ' ', 0U,  0U,
        0U,  9U,  'j', 'x', 'l', 'l', 10U, 0U,  0U,  0U,  0U,    'j', 'x', 'l', 'c',
    };
    memcpy(out->data + out->len, container, sizeof container);
    out->len += sizeof container;
}

static void put_size(tit_bits *out, uint32_t width, uint32_t height) {
    tit_put(out, 0x0AFFU, 16U);
    tit_put(out, 0U, 1U);
    tit_put_u32(out, &size_field, height);
    tit_put(out, 0U, 3U); /* the width is written out */
    tit_put_u32(out, &size_field, width);
}

bool tit_put_file_header(tit_bits *out, tit_pool *pool, uint32_t width, uint32_t height, const tit_format *format,
                         const tit_file *frames) {
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    if (frames->longest_side > LEVEL5_MAX_DIM || frames->pixels > LEVEL5_MAX_PIXELS || frames->is_wide ||
        format->bits > TIT_NARROW_BITS) {
        put_container(out);
    }
    put_size(out, width, height);
    if (!tit_put_format(out, pool, format, frames->is_wide) || !tit_bits_reserve(out, 1U)) {
        return false;
    }
    tit_align(out);
    return true;
}

bool tit_put_recording_header(tit_bits *out, const tit_recording_header *header) {
    static const tit_u32 ticks_field = {.offset = {100U, 1000U, 1U, 1U}, .bits = {0U, 0U, 10U, 30U}};
    static const tit_u32 loops_field = {.offset = {0U, 0U, 0U, 0U}, .bits = {0U, 3U, 16U, 32U}};
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    put_container(out);
    put_size(out, header->width, header->height);
    tit_put(out, 2U, 2U); /* not all defaults, but more fields */
    tit_put(out, 0U, 5U); /* not turned, no other size to be shown at, no preview */
    tit_put(out, 1U, 1U); /* animation */
    tit_put_u32(out, &ticks_field, header->ticks_per_second);
    tit_put(out, 0U, 2U); /* in one second */
    tit_put_u32(out, &loops_field, header->loops);
    tit_put(out, 0U, 1U); /* no codes of time */
    tit_put(out, 0U, 3U); /* 8-bit integers */
    tit_put(out, 1U, 1U); /* buffers of 16 bits suffice */
    tit_put(out, 0U, 3U); /* no alpha, not XYB */
    tit_put(out, 1U, 1U); /* sRGB */
    tit_put(out, 1U, 1U); /* default brightness */
    tit_put(out, 0U, 2U); /* no extensions */
    tit_put(out, 1U, 1U); /* default transform data */
    tit_align(out);
    return true;
}

/* What a recording has where a still picture has no crop, replaces all below, and is the last frame. */
static void put_showing(tit_bits *out, const tit_frame *f) {
    static const tit_u32 ticks_field = {.offset = {0U, 1U, 0U, 0U}, .bits = {0U, 0U, 8U, 32U}};
    const tit_showing *s = f->showing;
    tit_put(out, 0U, 2U); /* one pass */
    tit_put(out, s->is_placed ? 1U : 0U, 1U);
    if (s->is_placed) {
        tit_put_u32(out, &crop_field, tit_pack_signed((int32_t)s->left));
        tit_put_u32(out, &crop_field, tit_pack_signed((int32_t)s->top));
        tit_put_u32(out, &crop_field, f->width);
        tit_put_u32(out, &crop_field, f->height);
    }
    tit_put(out, s->is_added ? 1U : 0U, 2U);
    if (s->is_placed || s->is_added) {
        tit_put(out, s->below, 2U);
    }
    tit_put_u32(out, &ticks_field, s->ticks);
    tit_put(out, s->is_last ? 1U : 0U, 1U);
    if (!s->is_last) {
        tit_put(out, s->slot, 2U);
        if (!s->is_placed && !s->is_added && (s->ticks == 0U || s->slot != 0U)) {
            tit_put(out, s->keeps_itself ? 1U : 0U, 1U);
        }
    }
}

/* Where a frame lies that is shown, and what becomes of the picture below it. */
static void put_place(tit_bits *out, const tit_frame *f) {
    tit_put(out, f->is_part ? 1U : 0U, 1U);
    if (f->is_part) {
        tit_put_u32(out, &crop_field, 0U);
        tit_put_u32(out, &crop_field, tit_pack_signed((int32_t)f->top));
        tit_put_u32(out, &crop_field, f->width);
        tit_put_u32(out, &crop_field, f->height);
    }
    for (uint32_t i = 0; i < (f->has_alpha ? 2U : 1U); ++i) {
        if (f->kind == TIT_FRAME_ON_ALPHA) { /* colours too: readers differ about where alpha alone is added */
            tit_put(out, 1U | TIT_ALPHA_SLOT << 2U, 4U);
        } else {
            tit_put(out, 0U, 2U); /* replaces what is below */
            if (f->is_part) {
                tit_put(out, TIT_ALPHA_SLOT, 2U); /* and leaves the rest as it is there */
            }
        }
    }
    const bool is_last = f->kind != TIT_FRAME_ALPHA && !f->goes_on;
    tit_put(out, is_last ? 1U : 0U, 1U);
    if (!is_last) {
        tit_put(out, TIT_ALPHA_SLOT, 2U);
        tit_put(out, 0U, f->is_part ? 0U : 1U); /* kept as it is shown, which a part always is */
    }
}

static void put_fields(tit_bits *out, const tit_frame *f) {
    const bool sheet = f->kind == TIT_FRAME_SHEET;
    tit_put(out, 0U, 1U); /* not all defaults */
    tit_put(out, sheet ? 2U : 0U, 2U);
    tit_put(out, 1U, 1U); /* modular */
    if (f->has_patches) {
        tit_put(out, 1U | 1U << 2U, 6U); /* the flag with the value 2 */
    } else {
        tit_put(out, 0U, 2U);
    }
    tit_put(out, 0U, 3U); /* no YCbCr, no upsampling */
    if (f->has_alpha) {
        tit_put(out, 0U, 2U);
    }
    tit_put(out, (uint32_t)__builtin_ctz(f->group_dim / TIT_MIN_GROUP_DIM), 2U);
    if (sheet) {
        tit_put(out, 1U, 1U); /* a size of its own */
        tit_put_u32(out, &crop_field, f->width);
        tit_put_u32(out, &crop_field, f->height);
        tit_put(out, f->slot, 2U);
        tit_put(out, 1U, 1U); /* kept as it is coded */
    } else if (f->showing != NULL) {
        put_showing(out, f);
    } else {
        tit_put(out, 0U, 2U); /* one pass */
        put_place(out, f);
    }
    tit_put(out, 0U, 2U); /* no name */
    tit_put(out, 0U, 4U); /* no filters */
    tit_put(out, 0U, 4U); /* no extensions */
}

bool tit_put_frame_fields(tit_bits *out, const tit_frame *frame) {
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    put_fields(out, frame);
    return true;
}

bool tit_put_frame_header(tit_bits *out, const tit_frame *frame) {
    const uint32_t groups = tit_frame_group_count(frame);
    const uint32_t between = lf_group_count(frame) + 1U; /* and an empty section for the high frequencies */
    if (!tit_bits_reserve(out, FRONT_BYTES + ((size_t)groups + between + 1U) * SECTION_BYTES)) {
        return false;
    }
    put_fields(out, frame);
    tit_put(out, 0U, 1U); /* sections in their natural order */
    tit_align(out);
    if (groups > 1U) {
        tit_put_u32(out, &section_field, (uint32_t)frame->shared.size);
        for (uint32_t i = 0; i < between; ++i) {
            tit_put_u32(out, &section_field, 0U);
        }
    }
    for (uint32_t i = 0; i < groups; ++i) {
        tit_put_u32(out, &section_field, (uint32_t)frame->groups[i].size);
    }
    tit_align(out);
    return true;
}

bool tit_add_parts(tit_file *file, const tit_section *parts, uint32_t count) {
    tit_section *grown = tit_grow(file->parts, &file->capacity, (size_t)file->count + count, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    file->parts = grown;
    for (uint32_t i = 0; i < count; ++i) {
        if (parts[i].size > 0U) {
            grown[file->count++] = parts[i];
        }
    }
    return true;
}

bool tit_add_bits(tit_file *file, const tit_bits *bits) {
    return tit_add_parts(file, &(tit_section){bits->data, bits->len}, 1U);
}

void tit_count_frame(tit_file *file, uint32_t width, uint32_t height) {
    const uint32_t longer = (width > height) ? width : height;
    file->longest_side = (longer > file->longest_side) ? longer : file->longest_side;
    file->pixels += (uint64_t)width * height;
}

bool tit_add_frame(tit_file *file, const tit_frame *frame) {
    const uint32_t groups = tit_frame_group_count(frame);
    tit_bits front = {0};
    tit_count_frame(file, frame->width, frame->height);
    file->is_refused =
        file->is_refused || tit_section_count(frame->width, frame->height, frame->group_dim) > TIT_MAX_SECTIONS;
    return tit_put_frame_header(&front, frame) && tit_add_bits(file, &front) &&
           (groups == 1U || tit_add_parts(file, &frame->shared, 1U)) && tit_add_parts(file, frame->groups, groups);
}

/* A stretch of the file that is copied at once, whatever parts it comes from. */
typedef struct join_work {
    const tit_file *file;
    uint8_t *joined;
    size_t size;
} join_work;

static void copy_stretch(void *context, uint32_t worker, uint32_t index) {
    const join_work *w = context;
    (void)worker;
    const size_t first = (size_t)index * JOIN_BYTES;
    const size_t end = (w->size - first > JOIN_BYTES) ? first + JOIN_BYTES : w->size;
    size_t at = 0; /* where the part begins */
    for (uint32_t i = 0; i < w->file->count && at < end; ++i) {
        const tit_section *part = &w->file->parts[i];
        const size_t from = (first > at) ? first : at;
        const size_t to = (end < at + part->size) ? end : at + part->size;
        if (from < to) {
            memcpy(w->joined + from, part->data + (from - at), to - from);
        }
        at += part->size;
    }
}

size_t tit_file_size(const tit_file *file) {
    size_t size = 0;
    for (uint32_t i = 0; i < file->count; ++i) {
        size += file->parts[i].size;
    }
    return size;
}

uint8_t *tit_join_file(tit_pool *pool, const tit_file *file, size_t *size) {
    join_work w = {.file = file, .size = tit_file_size(file)};
    w.joined = malloc(w.size);
    if (w.joined != NULL) {
        tit_pool_run_last(pool, (uint32_t)((w.size + JOIN_BYTES - 1U) / JOIN_BYTES), copy_stretch, &w);
        *size = w.size;
    }
    return w.joined;
}
