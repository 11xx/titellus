#include "frame.h"

enum {
    LEVEL5_MAX_DIM = 262144,
    LEVEL5_MAX_PIXELS = 268435456,
    FRONT_BYTES = 160,
    SECTION_BYTES = 4, /* at most, of an entry in the table */
    LF_GROUP_GROUPS = 8, /* groups along the side of a group of the lowest frequencies, which are empty here */
    QUANT_TABLES = 17,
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

uint32_t tit_frame_stream(const tit_frame *frame, uint32_t group) {
    return 1U + 3U * lf_group_count(frame) + QUANT_TABLES + group;
}

bool tit_put_file_header(tit_bits *out, uint32_t width, uint32_t height, bool has_alpha) {
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    if (width > LEVEL5_MAX_DIM || height > LEVEL5_MAX_DIM || (uint64_t)width * height > LEVEL5_MAX_PIXELS) {
        /* Level 10 has to be announced, and only a container can. Its last box runs to the end of the file. */
        static const uint8_t container[] = {
            0U,  0U,  0U,  12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U, 0U,  0U,  0U,  20U, 'f',
            't', 'y', 'p', 'j', 'x', 'l', ' ', 0U,  0U,  0U,  0U,    'j', 'x', 'l', ' ', 0U,  0U,
            0U,  9U,  'j', 'x', 'l', 'l', 10U, 0U,  0U,  0U,  0U,    'j', 'x', 'l', 'c',
        };
        memcpy(out->data + out->len, container, sizeof container);
        out->len += sizeof container;
    }
    tit_put(out, 0x0AFFU, 16U);
    tit_put(out, 0U, 1U);
    tit_put_u32(out, &size_field, height);
    tit_put(out, 0U, 3U); /* the width is written out */
    tit_put_u32(out, &size_field, width);

    tit_put(out, 0U, 2U); /* not all defaults, no orientation or animation */
    tit_put(out, 0U, 3U); /* 8-bit integers */
    tit_put(out, 1U, 1U); /* 16-bit buffers suffice */
    tit_put(out, has_alpha ? 1U : 0U, 2U);
    if (has_alpha) {
        tit_put(out, 1U, 1U); /* 8-bit alpha that is not multiplied in */
    }
    tit_put(out, 0U, 1U); /* not XYB */
    tit_put(out, 1U, 1U); /* sRGB */
    tit_put(out, 0U, 2U); /* no extensions */
    tit_put(out, 1U, 1U); /* default transform data */
    tit_align(out);
    return true;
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
    } else {
        tit_put(out, 0U, 3U); /* one pass, no crop */
        tit_put(out, 0U, f->has_alpha ? 4U : 2U); /* replaces what is below */
        tit_put(out, 1U, 1U); /* the last frame */
    }
    tit_put(out, 0U, 2U); /* no name */
    tit_put(out, 0U, 4U); /* no filters */
    tit_put(out, 0U, 4U); /* no extensions */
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
