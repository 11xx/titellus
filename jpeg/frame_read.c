#include "frame_read.h"

#include <string.h>

#include "ac_read.h"
#include "cpu.h"
#include "follow.h"
#include "read_header.h"
#include "read_profile.h"
#include "read_transform.h"

#define ALWAYS_INLINE inline __attribute__((always_inline))

enum {
    FLAG_SMOOTHING = 128, /* that says to leave smoothing out, which only concerns pixels */
    GREY_CHANNEL = 1,
    DC_PLANES = 3,
    TREE_NODES_LEAST = 1024,
    MOST_BLOCK_SIDE = 65536 / 8, /* of a JPEG */
};

/* What is told of the blocks of a low group: two planes of factors, the kinds of blocks, and how to smooth them. */
enum {
    ABOUT_FACTORS_X = 0,
    ABOUT_FACTORS_B,
    ABOUT_KINDS,
    ABOUT_SMOOTHING,
    ABOUT_PLANES,
};

typedef struct reader {
    tit_guard *guard;
    tit_pool *pool;
    const uint8_t *data;
    size_t size;
    tij_jpeg *jpeg;
    bool is_rgb;
    tit_frame_header header;
    uint32_t passes;
    uint32_t shifts[TIJ_MOST_PASSES];
    uint32_t factors[TIJ_CHANNELS]; /* sampling factors, by the numbers of the format */
    tij_ac_frame ac;
    uint8_t *low; /* context of each block */
    int8_t *follow[TIJ_CHANNELS]; /* how chroma follows luma in each tile */
    int32_t dc_offsets[TIJ_CHANNELS];
    tit_coding coding; /* of all that is coded like pixels */
    tit_in in; /* the first section, or the only one */
} reader;

static titellus_status fault(const tit_in *in) {
    return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
}

/* Reads what the usual header of a frame does not keep. A JPEG makes a plain frame, so any other one is refused. */
static titellus_status read_front(reader *r, const tit_picture_header *picture, uint64_t at) {
    static const tit_u32 count_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 3U}};
    static const tit_u32 steps_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 1U}};
    tit_in in = tit_in_open(r->data + at, r->size - (size_t)at);
    if (tit_in_read(&in, 4U) != 0U || picture->is_xyb) { /* all defaults, or no usual frame, or not one of blocks */
        return tit_in_failed(&in) ? tit_in_fault(&in) : TITELLUS_UNSUPPORTED;
    }
    if ((tit_in_read_u64(&in) & ~(uint64_t)FLAG_SMOOTHING) != 0U) {
        return tit_in_failed(&in) ? tit_in_fault(&in) : TITELLUS_UNSUPPORTED;
    }
    r->is_rgb = !tit_in_flag(&in);
    for (uint32_t c = 0; !r->is_rgb && c < TIJ_CHANNELS; ++c) {
        r->factors[c] = tit_in_read(&in, 2U);
    }
    if (tit_in_read(&in, 2U) != 0U) {
        return tit_in_failed(&in) ? tit_in_fault(&in) : TITELLUS_UNSUPPORTED;
    }
    r->passes = tit_in_read_u32(&in, &count_field);
    if (r->passes > 1U) {
        const uint32_t steps = tit_in_read_u32(&in, &steps_field);
        for (uint32_t i = 0; i + 1U < r->passes; ++i) {
            r->shifts[i] = tit_in_read(&in, 2U);
        }
        (void)steps;
    }
    return tit_in_failed(&in) ? tit_in_fault(&in) : TITELLUS_OK;
}

/* Fills in the size of the JPEG, and makes room for its coefficients. */
static titellus_status open_blocks(reader *r, const tit_picture_header *picture) {
    tij_jpeg *j = r->jpeg;
    const bool is_grey = j->component_count == 1U;
    j->width = picture->width;
    j->height = picture->height;
    if (is_grey && r->is_rgb) {
        return TITELLUS_UNSUPPORTED;
    }
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        const uint32_t i = tij_component_of(c, j->component_count, r->is_rgb);
        if (is_grey && c != GREY_CHANNEL) {
            if (r->factors[c] != r->factors[GREY_CHANNEL]) {
                return TITELLUS_UNSUPPORTED;
            }
            continue;
        }
        j->components[i].across = (r->factors[c] == 1U || r->factors[c] == 2U) ? 2 : 1;
        j->components[i].down = (r->factors[c] == 1U || r->factors[c] == 3U) ? 2 : 1;
        r->ac.components[c] = &j->components[i];
    }
    const uint32_t across = tij_most_across(j);
    const uint32_t down = tij_most_down(j);
    r->ac.columns = tij_divide_up(j->width, 8U * across) * across;
    r->ac.rows = tij_divide_up(j->height, 8U * down) * down;
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        const tij_component *p = &j->components[tij_component_of(c, j->component_count, r->is_rgb)];
        r->ac.shifts.x[c] = (uint8_t)(across / p->across - 1U);
        r->ac.shifts.y[c] = (uint8_t)(down / p->down - 1U);
    }
    titellus_status status = tij_jpeg_open_blocks(r->guard, j);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_guard_start(r->guard, tij_most_scan_blocks(j) + tij_work_for_bytes(r->size));
    r->low = tit_guard_calloc(r->guard, r->ac.columns, r->ac.rows);
    r->ac.low = r->low;
    const uint32_t tiles = tij_divide_up(r->ac.columns, TIJ_TILE_BLOCKS);
    for (uint32_t c = 0; c < TIJ_CHANNELS; c += 2U) {
        r->follow[c] = tit_guard_calloc(r->guard, tiles, tij_divide_up(r->ac.rows, TIJ_TILE_BLOCKS));
        status = (r->follow[c] == NULL) ? tit_guard_status(r->guard) : status;
    }
    return (r->low == NULL) ? tit_guard_status(r->guard) : status;
}

/* Reads the headers, up to the first section. */
static titellus_status read_headers(reader *r, uint8_t **profile, size_t *profile_size) {
    tit_in in = tit_in_open(r->data, r->size);
    tit_picture_header picture;
    titellus_status status = tit_picture_header_read(&in, &picture);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (picture.has_preview || picture.has_animation || picture.extras > 0U || picture.depth != 8U ||
        picture.width > 65535U || picture.height > 65535U ||
        (picture.colours == 1U) != (r->jpeg->component_count == 1U)) {
        return TITELLUS_UNSUPPORTED;
    }
    if (picture.has_profile) {
        tit_coded_profile coded = {0};
        status = tit_profile_skip(r->guard, &in, &coded);
        if (status == TITELLUS_OK) {
            status = tit_profile_decode(r->guard, &coded, profile, profile_size);
        }
        tit_guard_free(r->guard, coded.bytes);
        if (status != TITELLUS_OK || !tit_in_align(&in)) {
            return (status != TITELLUS_OK) ? status : fault(&in);
        }
    }
    if (tit_in_failed(&in)) {
        return tit_in_fault(&in);
    }
    uint64_t at = (uint64_t)(tit_in_place(&in) - r->data);
    if (at >= r->size) {
        return TITELLUS_CUT_OFF;
    }
    status = read_front(r, &picture, at);
    if (status == TITELLUS_OK) {
        status = tit_frame_header_read(r->guard, &picture, r->data, r->size, &at, false, &r->header);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    if (r->header.is_placed || !r->header.is_last || r->header.modular) {
        return TITELLUS_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < r->header.section_count; ++i) {
        const tit_frame_section *s = &r->header.sections[i];
        if (s->at > r->size || s->size > r->size - s->at) {
            return TITELLUS_CUT_OFF;
        }
    }
    return open_blocks(r, &picture);
}

/* The section with this number, or the one that holds everything as far as it has been read. */
static tit_in open_section(const reader *r, uint32_t index) {
    if (tit_frame_is_single(&r->header) && index > 0U) {
        return r->in;
    }
    const tit_frame_section *s = &r->header.sections[index];
    return tit_in_open(r->data + s->at, s->size);
}

/* Reads what all groups share, up to the groups of the lowest frequencies. */
static titellus_status read_first_section(reader *r) {
    static const tit_u32 units_field = {.offset = {84U, 256U, 2U, 258U}, .bits = {0U, 0U, 8U, 16U}};
    tit_in *in = &r->in;
    if (!tit_in_flag(in)) {
        tit_in_skip_halves(in, TIJ_CHANNELS); /* steps of the lowest frequencies, which the tables tell exactly */
    }
    tit_in_read_u32(in, &tij_scale_field);
    tit_in_read_u32(in, &tij_low_scale_field);
    titellus_status status = tij_ac_read_contexts(r->guard, in, &r->ac.contexts);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (tit_in_flag(in) || tit_in_read_u32(in, &units_field) != TIJ_FACTOR_UNITS || tit_in_read(in, 32U) != 0U ||
        tit_in_read(in, 16U) != 0x8080U) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED;
    }
    if (!tit_in_flag(in)) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_OK;
    }
    const uint64_t blocks = (uint64_t)r->ac.columns * r->ac.rows;
    status = tit_coding_read(r->guard, in, TREE_NODES_LEAST + blocks, &r->coding);
    return (status == TITELLUS_DAMAGED) ? fault(in) : status;
}

/* The blocks of a low group. */
typedef struct low_area {
    uint32_t left;
    uint32_t top;
    uint32_t columns;
    uint32_t rows;
} low_area;

static low_area area_of(const reader *r, uint32_t group) {
    const uint32_t across = tij_divide_up(r->ac.columns, TIJ_LOW_GROUP_BLOCKS);
    low_area a = {.left = group % across * TIJ_LOW_GROUP_BLOCKS, .top = group / across * TIJ_LOW_GROUP_BLOCKS};
    a.columns = (r->ac.columns - a.left < TIJ_LOW_GROUP_BLOCKS) ? r->ac.columns - a.left : TIJ_LOW_GROUP_BLOCKS;
    a.rows = (r->ac.rows - a.top < TIJ_LOW_GROUP_BLOCKS) ? r->ac.rows - a.top : TIJ_LOW_GROUP_BLOCKS;
    return a;
}

/* Reads planes that are coded like pixels, whose sizes are filled in. Closing the stream is up to the caller. */
static titellus_status read_planes(const reader *r, tit_in *in, tit_modular *m, const tit_plane *planes, uint32_t count,
                                   uint32_t stream) {
    tit_modular_open(m, 8U);
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        status = tit_modular_insert(r->guard, m, i, planes[i]);
    }
    if (status == TITELLUS_OK) {
        status = tit_modular_read_front(r->guard, in, m);
    }
    if (status == TITELLUS_OK) {
        status = tit_modular_read_planes(r->guard, in, m, m->count, stream, &r->coding);
    }
    if (status == TITELLUS_OK) {
        status = tit_modular_undo(r->guard, m);
    }
    if (status == TITELLUS_OK && m->count != count) {
        status = TITELLUS_DAMAGED;
    }
    return (status == TITELLUS_DAMAGED) ? fault(in) : status;
}

/* Puts the lowest frequencies into the blocks. False when a JPEG cannot have them. */
static bool place_dc(reader *r, const low_area *a, const tit_modular *m) {
    static const uint8_t channels[DC_PLANES] = {1, 0, 2};
    for (uint32_t i = 0; i < DC_PLANES; ++i) {
        const uint32_t c = channels[i];
        const tit_plane *p = &m->planes[i];
        tij_component *to = r->ac.components[c];
        for (uint32_t y = 0; to != NULL && y < p->height; ++y) {
            const size_t row = ((size_t)(a->top >> r->ac.shifts.y[c]) + y) * to->columns;
            int16_t *block = to->blocks + (row + (a->left >> r->ac.shifts.x[c])) * TIJ_COEFFICIENTS;
            for (uint32_t x = 0; x < p->width; ++x, block += TIJ_COEFFICIENTS) {
                const int64_t value = (int64_t)p->data[(size_t)y * p->stride + x];
                if (value > 4 * TIJ_MOST_VALUE || value < -4 * TIJ_MOST_VALUE) {
                    return false;
                }
                block[0] = (int16_t)value;
            }
        }
    }
    if (r->ac.contexts.low_contexts == 1U) {
        return true;
    }
    for (uint32_t y = 0; y < a->rows; ++y) {
        for (uint32_t x = 0; x < a->columns; ++x) {
            int32_t dc[TIJ_CHANNELS];
            for (uint32_t i = 0; i < DC_PLANES; ++i) {
                const uint32_t c = channels[i];
                const tit_plane *p = &m->planes[i];
                dc[c] = p->data[(size_t)(y >> r->ac.shifts.y[c]) * p->stride + (x >> r->ac.shifts.x[c])];
            }
            r->low[(size_t)(a->top + y) * r->ac.columns + a->left + x] = (uint8_t)tij_low_context(&r->ac.contexts, dc);
        }
    }
    return true;
}

/* Checks that all blocks are of 8 by 8, and keeps the factors between the channels. */
static titellus_status place_about(reader *r, const low_area *a, const tit_modular *m) {
    const tit_plane *kinds = &m->planes[ABOUT_KINDS];
    for (uint32_t x = 0; x < kinds->width; ++x) {
        if (kinds->data[x] != 0) {
            return TITELLUS_UNSUPPORTED;
        }
    }
    const uint32_t across = tij_divide_up(r->ac.columns, TIJ_TILE_BLOCKS);
    for (uint32_t i = 0; i < 2U; ++i) {
        const tit_plane *p = &m->planes[ABOUT_FACTORS_X + i];
        int8_t *to = r->follow[2U * i] + (size_t)(a->top / TIJ_TILE_BLOCKS) * across + a->left / TIJ_TILE_BLOCKS;
        for (uint32_t y = 0; y < p->height; ++y) {
            for (uint32_t x = 0; x < p->width; ++x) {
                const int32_t factor = p->data[(size_t)y * p->stride + x];
                if (factor < INT8_MIN || factor > INT8_MAX) {
                    return TITELLUS_DAMAGED;
                }
                to[(size_t)y * across + x] = (int8_t)factor;
            }
        }
    }
    return TITELLUS_OK;
}

static titellus_status read_low_group(reader *r, uint32_t group, tit_in *in) {
    const low_area a = area_of(r, group);
    const uint32_t groups = tit_frame_low_groups(&r->header);
    static const uint8_t channels[DC_PLANES] = {1, 0, 2};
    if (tit_in_read(in, 2U) != 0U) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED; /* finer steps than a JPEG has */
    }
    tit_plane planes[ABOUT_PLANES] = {0};
    for (uint32_t i = 0; i < DC_PLANES; ++i) {
        planes[i].width = a.columns >> r->ac.shifts.x[channels[i]];
        planes[i].height = a.rows >> r->ac.shifts.y[channels[i]];
    }
    tit_modular m;
    titellus_status status = read_planes(r, in, &m, planes, DC_PLANES, 1U + group);
    if (status == TITELLUS_OK && !place_dc(r, &a, &m)) {
        status = fault(in);
    }
    tit_modular_close(r->guard, &m);
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t blocks = tit_in_read(in, tij_ceil_log2(a.columns * a.rows)) + 1U;
    if (blocks != a.columns * a.rows) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED;
    }
    memset(planes, 0, sizeof planes);
    for (uint32_t i = ABOUT_FACTORS_X; i <= ABOUT_FACTORS_B; ++i) {
        planes[i].width = tij_divide_up(a.columns, TIJ_TILE_BLOCKS);
        planes[i].height = tij_divide_up(a.rows, TIJ_TILE_BLOCKS);
        planes[i].shift_x = 3;
        planes[i].shift_y = 3;
    }
    planes[ABOUT_KINDS].width = blocks;
    planes[ABOUT_KINDS].height = 2;
    planes[ABOUT_SMOOTHING].width = a.columns;
    planes[ABOUT_SMOOTHING].height = a.rows;
    status = read_planes(r, in, &m, planes, ABOUT_PLANES, 1U + 2U * groups + group);
    if (status == TITELLUS_OK) {
        status = place_about(r, &a, &m);
    }
    tit_modular_close(r->guard, &m);
    return status;
}

/* Reads the tables of quantisation, which have to be those of a JPEG. */
static titellus_status read_quants(reader *r, tit_in *in) {
    enum { RAW = 7, OTHER_TABLES = 16 };
    tij_jpeg *j = r->jpeg;
    if (tit_in_flag(in) || tit_in_read(in, 3U) != RAW || tit_in_read(in, 16U) != TIJ_QUANT_UNIT) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED;
    }
    tit_plane planes[TIJ_CHANNELS] = {{.width = 8, .height = 8}, {.width = 8, .height = 8}, {.width = 8, .height = 8}};
    tit_modular m;
    titellus_status status = read_planes(r, in, &m, planes, TIJ_CHANNELS, 1U + 3U * tit_frame_low_groups(&r->header));
    bool is_filled[TIJ_QUANT_TABLES] = {false};
    for (uint32_t c = 0; c < TIJ_CHANNELS && status == TITELLUS_OK; ++c) {
        if (r->ac.components[c] == NULL) {
            continue;
        }
        const uint32_t table = r->ac.components[c]->quant;
        const tit_plane *p = &m.planes[c];
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            const int32_t value = p->data[(size_t)(tij_zigzag[i] % 8U) * p->stride + tij_zigzag[i] / 8U];
            uint16_t *to = &j->quants[table].values[i];
            if (value <= 0 || value > ((j->quants[table].precision > 0U) ? UINT16_MAX : UINT8_MAX) ||
                (is_filled[table] && *to != value)) {
                status = TITELLUS_DAMAGED;
                break;
            }
            *to = (uint16_t)value;
        }
        is_filled[table] = true;
        r->dc_offsets[c] = r->is_rgb ? 1024 / (int32_t)j->quants[table].values[0] : 0;
    }
    tit_modular_close(r->guard, &m);
    for (uint32_t i = 0; i < j->quant_count && status == TITELLUS_OK; ++i) {
        if (!is_filled[i]) { /* one that no component uses is told to equal the one before */
            if (i == 0U) {
                return TITELLUS_DAMAGED;
            }
            memcpy(j->quants[i].values, j->quants[i - 1U].values, sizeof j->quants[i].values);
        }
    }
    for (uint32_t i = 0; i < OTHER_TABLES && status == TITELLUS_OK; ++i) {
        if (tit_in_read(in, 3U) != 0U) {
            return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_UNSUPPORTED;
        }
    }
    return status;
}

static titellus_status read_shared_coefficients(reader *r, tit_in *in) {
    titellus_status status = read_quants(r, in);
    if (status != TITELLUS_OK) {
        return status;
    }
    r->ac.sets = tit_in_read(in, tij_ceil_log2(tit_frame_groups(&r->header))) + 1U;
    if (r->ac.sets > TIJ_MOST_SETS) {
        return TITELLUS_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < r->passes && status == TITELLUS_OK; ++i) {
        r->ac.passes[i].shift = r->shifts[i];
        status = tij_ac_read_pass(r->guard, in, &r->ac, &r->ac.passes[i]);
    }
    return (status == TITELLUS_DAMAGED) ? fault(in) : status;
}

/* Adds what follows from luma to a block of chroma. False when a sum is one that no JPEG has. */
static bool follow_block(const int16_t *luma, int16_t *chroma, const int64_t *steps) {
    bool ok = true;
    for (uint32_t i = 1; i < TIJ_COEFFICIENTS; ++i) {
        const int64_t sum = chroma[i] + tij_follow_guess(luma[i], steps[i]);
        ok = ok && sum >= -TIJ_MOST_VALUE && sum <= TIJ_MOST_VALUE;
        chroma[i] = (int16_t)sum;
    }
    return ok;
}

/* The same for steps below SMALL_STEP, whose products fit into 32 bits. */
static ALWAYS_INLINE bool follow_quickly(const int16_t *luma, int16_t *chroma, const int32_t *steps) {
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
        const int32_t guess = (luma[i] * steps[i] + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
        const int32_t sum = chroma[i] + guess;
        wrong |= (uint32_t)(sum + TIJ_MOST_VALUE + 1) | (uint32_t)(TIJ_MOST_VALUE + 1 - sum); /* all below 4096 */
        chroma[i] = (int16_t)sum;
    }
    return wrong < 2U * (TIJ_MOST_VALUE + 1U);
}

#if TIT_X86
TIT_AVX2 static bool follow_quickly_avx2(const int16_t *luma, int16_t *chroma, const int32_t *steps) {
    return follow_quickly(luma, chroma, steps);
}
#endif

static bool follow_small(const int16_t *luma, int16_t *chroma, const int32_t *steps) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return follow_quickly_avx2(luma, chroma, steps);
    }
#endif
    return follow_quickly(luma, chroma, steps);
}

/* Adds to the coefficients of chroma what follows from those of luma, for the blocks of one group. */
static bool follow_luma(const reader *r, uint32_t c, const low_area *a) {
    enum { SMALL_STEP = 1 << 16 };
    const tij_component *luma = r->ac.components[1];
    const tij_component *p = r->ac.components[c];
    const uint32_t tiles = tij_divide_up(r->ac.columns, TIJ_TILE_BLOCKS);
    int32_t ratios[TIJ_COEFFICIENTS];
    int64_t steps[TIJ_COEFFICIENTS] = {0};
    int32_t small_steps[TIJ_COEFFICIENTS] = {0};
    bool is_small = true;
    tij_follow_ratios(r->jpeg->quants[luma->quant].values, r->jpeg->quants[p->quant].values, ratios);
    int32_t last = 0; /* factor that the steps are for */
    bool ok = true;
    for (uint32_t y = a->top; y < a->top + a->rows; ++y) {
        for (uint32_t x = a->left; x < a->left + a->columns; ++x) {
            const int32_t factor = r->follow[c][(size_t)(y / TIJ_TILE_BLOCKS) * tiles + x / TIJ_TILE_BLOCKS];
            if (factor == 0) {
                continue;
            }
            if (factor != last) {
                is_small = true;
                for (uint32_t i = 1; i < TIJ_COEFFICIENTS; ++i) {
                    steps[i] = tij_follow_step(ratios[i], tij_follow_scale(factor));
                    small_steps[i] = (int32_t)steps[i];
                    is_small = is_small && steps[i] < SMALL_STEP && steps[i] > -SMALL_STEP;
                }
                last = factor;
            }
            const size_t at = ((size_t)y * p->columns + x) * TIJ_COEFFICIENTS;
            int16_t *chroma = p->blocks + at;
            const int16_t dc = chroma[0];
            chroma[0] = 0;
            ok &= is_small ? follow_small(luma->blocks + at, chroma, small_steps)
                           : follow_block(luma->blocks + at, chroma, steps);
            chroma[0] = dc;
        }
    }
    return ok;
}

static titellus_status read_group(reader *r, uint32_t group, tit_in *in) {
    const uint32_t groups = tit_frame_groups(&r->header);
    const uint32_t first = 2U + tit_frame_low_groups(&r->header);
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < r->passes && status == TITELLUS_OK; ++i) {
        tit_in own = (in != NULL) ? *in : open_section(r, first + i * groups + group);
        status = tij_ac_read_group(r->guard, &own, &r->ac, &r->ac.passes[i], group);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t across = tij_divide_up(r->ac.columns, TIJ_GROUP_BLOCKS);
    low_area a = {.left = group % across * TIJ_GROUP_BLOCKS, .top = group / across * TIJ_GROUP_BLOCKS};
    a.columns = (r->ac.columns - a.left < TIJ_GROUP_BLOCKS) ? r->ac.columns - a.left : TIJ_GROUP_BLOCKS;
    a.rows = (r->ac.rows - a.top < TIJ_GROUP_BLOCKS) ? r->ac.rows - a.top : TIJ_GROUP_BLOCKS;
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        const tij_component *p = r->ac.components[c];
        const uint32_t shift_x = r->ac.shifts.x[c];
        const uint32_t shift_y = r->ac.shifts.y[c];
        for (uint32_t y = 0; r->dc_offsets[c] != 0 && p != NULL && y < a.rows >> shift_y; ++y) {
            int16_t *block =
                p->blocks + (((size_t)(a.top >> shift_y) + y) * p->columns + (a.left >> shift_x)) * TIJ_COEFFICIENTS;
            for (uint32_t x = 0; x < a.columns >> shift_x; ++x, block += TIJ_COEFFICIENTS) {
                block[0] = (int16_t)(block[0] - r->dc_offsets[c]);
            }
        }
    }
    bool may_follow = r->jpeg->component_count == TIJ_COMPONENTS; /* where all channels are of one size */
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        may_follow = may_follow && r->ac.shifts.x[c] == 0U && r->ac.shifts.y[c] == 0U;
    }
    return (!may_follow || (follow_luma(r, 0U, &a) && follow_luma(r, 2U, &a))) ? TITELLUS_OK : TITELLUS_DAMAGED;
}

static void read_low_piece(void *context, uint32_t worker, uint32_t index) {
    reader *r = context;
    (void)worker;
    tit_in in = open_section(r, 1U + index);
    if (tit_guard_status(r->guard) == TITELLUS_OK) {
        const titellus_status status = read_low_group(r, index, &in);
        if (status != TITELLUS_OK) {
            tit_guard_fail(r->guard, status);
        }
    }
}

static void read_piece(void *context, uint32_t worker, uint32_t index) {
    reader *r = context;
    (void)worker;
    if (tit_guard_status(r->guard) == TITELLUS_OK) {
        const titellus_status status = read_group(r, index, NULL);
        if (status != TITELLUS_OK) {
            tit_guard_fail(r->guard, status);
        }
    }
}

static titellus_status read_sections(reader *r) {
    r->in = open_section(r, 0U);
    titellus_status status = read_first_section(r);
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t low_groups = tit_frame_low_groups(&r->header);
    if (tit_frame_is_single(&r->header)) {
        status = read_low_group(r, 0U, &r->in);
        if (status == TITELLUS_OK) {
            status = read_shared_coefficients(r, &r->in);
        }
        return (status == TITELLUS_OK) ? read_group(r, 0U, &r->in) : status;
    }
    tit_pool_run(r->pool, low_groups, read_low_piece, r);
    status = tit_guard_status(r->guard);
    if (status == TITELLUS_OK) {
        tit_in in = open_section(r, 1U + low_groups);
        status = read_shared_coefficients(r, &in);
    }
    if (status == TITELLUS_OK) {
        tit_pool_run(r->pool, tit_frame_groups(&r->header), read_piece, r);
        status = tit_guard_status(r->guard);
    }
    return status;
}

titellus_status tij_frame_read(tit_guard *guard, tit_pool *pool, const uint8_t *data, size_t size, tij_jpeg *jpeg,
                               uint8_t **profile, size_t *profile_size) {
    reader *r = tit_guard_calloc(guard, 1U, sizeof *r);
    if (r == NULL) {
        return tit_guard_status(guard);
    }
    r->guard = guard;
    r->pool = pool;
    r->data = data;
    r->size = size;
    r->jpeg = jpeg;
    titellus_status status = read_headers(r, profile, profile_size);
    if (status == TITELLUS_OK) {
        status = read_sections(r);
    }
    for (uint32_t i = 0; i < TIJ_MOST_PASSES; ++i) {
        tit_codes_close(guard, &r->ac.passes[i].codes);
    }
    tit_coding_close(guard, &r->coding);
    tit_guard_free(guard, r->low);
    tit_guard_free(guard, r->follow[0]);
    tit_guard_free(guard, r->follow[2]);
    tit_frame_header_close(guard, &r->header);
    tit_guard_free(guard, r);
    return status;
}
