#include "read_header.h"

#include "format.h"
#include "read_codes.h"

enum {
    SIGNATURE = 0x0AFF,
    FLAG_NOISE = 1,
    FLAG_PATCHES = 2,
    FLAG_SPLINES = 16,
    FLAG_LOW_FRAME = 32,
    BLOCK = 8,
    PERMUTATION_CONTEXTS = 8,
    MOST_SECTIONS = 1 << 26,
    LEAST_ENTRY_BITS = 12, /* of a section in the table */
    MOST_WHOLE_BITS = 31,
    MOST_PREVIEW = 4096,
    MOST_GAMMA = 10000000, /* stands for 1 */
    HALF_ONE = 0x3C00, /* 1 as a number with a fraction in 16 bits; greater positive ones are greater as whole ones */
    HALF_INFINITE = 0x7C00,
    HALF_MINUS_ZERO = 0x8000,
    SPACE_RGB = 0,
    SPACE_GREY = 1,
    SPACE_XYB = 2,
    CUSTOM = 2,
    WHITE_D65 = 1,
    WHITE_DCI = 11,
    PRIMARIES_P3 = 11,
    PRIMARIES_SRGB = 1,
    CURVE_SRGB = 13,
};

/* The choices that the format knows, as bits. */
enum {
    SPACES = 0xF,
    WHITES = 1 << 1 | 1 << 2 | 1 << 10 | 1 << 11,
    PRIMARIES = 1 << 1 | 1 << 2 | 1 << 9 | 1 << 11,
    CURVES = 1 << 1 | 1 << 2 | 1 << 8 | 1 << 13 | 1 << 16 | 1 << 17 | 1 << 18,
    INTENTS = 0xF,
    EXTRA_TYPES = 0x1807F,
};

typedef enum extra_type {
    EXTRA_ALPHA = 0,
    EXTRA_DEPTH = 1,
    EXTRA_SPOT = 2,
    EXTRA_SELECTION = 3,
    EXTRA_BLACK = 4,
    EXTRA_FILTER_ARRAY = 5,
    EXTRA_THERMAL = 6,
    EXTRA_OPTIONAL = 16,
} extra_type;

/* One of the choices whose bits are set. */
static uint32_t read_choice(tit_in *in, uint32_t allowed) {
    static const tit_u32 field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 6U}};
    const uint32_t choice = tit_in_read_u32(in, &field);
    tit_in_spoil_unless(in, choice < 32U && (allowed >> (choice & 31U) & 1U) != 0U);
    return choice;
}

static void skip_name(tit_in *in) {
    static const tit_u32 field = {.offset = {0U, 0U, 16U, 48U}, .bits = {0U, 4U, 5U, 10U}};
    const uint32_t length = tit_in_read_u32(in, &field);
    tit_in_skip(in, (uint64_t)length * 8U);
}

/* Extensions may be left out by readers that do not know them. */
static void skip_extensions(tit_in *in) {
    uint64_t total = 0;
    for (uint64_t kinds = tit_in_read_u64(in); kinds != 0U; kinds &= kinds - 1U) {
        const uint64_t bits = tit_in_read_u64(in);
        total = (bits > UINT64_MAX - total) ? UINT64_MAX : total + bits;
    }
    if (total > 0U) {
        tit_in_skip(in, total);
    }
}

static const uint64_t MOST_PIXELS = UINT64_C(1) << 40; /* that the highest level of the format allows */

static uint32_t side_from_ratio(uint32_t ratio, uint32_t height) {
    static const uint8_t parts[8][2] = {{0, 1}, {1, 1}, {12, 10}, {4, 3}, {3, 2}, {16, 9}, {5, 4}, {2, 1}};
    return (uint32_t)((uint64_t)height * parts[ratio][0] / parts[ratio][1]);
}

static void read_size(tit_in *in, uint32_t *width, uint32_t *height) {
    static const tit_u32 field = {.offset = {1U, 1U, 1U, 1U}, .bits = {9U, 13U, 18U, 30U}};
    const bool in_blocks = tit_in_flag(in);
    *height = in_blocks ? (tit_in_read(in, 5U) + 1U) * BLOCK : tit_in_read_u32(in, &field);
    const uint32_t ratio = tit_in_read(in, 3U);
    if (ratio != 0U) {
        *width = side_from_ratio(ratio, *height);
    } else {
        *width = in_blocks ? (tit_in_read(in, 5U) + 1U) * BLOCK : tit_in_read_u32(in, &field);
    }
}

static void read_preview_size(tit_in *in, uint32_t *width, uint32_t *height) {
    static const tit_u32 blocks = {.offset = {16U, 32U, 1U, 33U}, .bits = {0U, 0U, 5U, 9U}};
    static const tit_u32 samples = {.offset = {1U, 65U, 321U, 1345U}, .bits = {6U, 8U, 10U, 12U}};
    const bool in_blocks = tit_in_flag(in);
    const tit_u32 *field = in_blocks ? &blocks : &samples;
    const uint32_t unit = in_blocks ? BLOCK : 1U;
    *height = tit_in_read_u32(in, field) * unit;
    const uint32_t ratio = tit_in_read(in, 3U);
    *width = (ratio != 0U) ? side_from_ratio(ratio, *height) : tit_in_read_u32(in, field) * unit;
}

/* Gives the bits of whole numbers, and 0 for numbers with a fraction. */
static uint32_t read_depth(tit_in *in) {
    static const tit_u32 whole = {.offset = {8U, 10U, 12U, 1U}, .bits = {0U, 0U, 0U, 6U}};
    static const tit_u32 fraction = {.offset = {32U, 16U, 24U, 1U}, .bits = {0U, 0U, 0U, 6U}};
    if (!tit_in_flag(in)) {
        const uint32_t bits = tit_in_read_u32(in, &whole);
        tit_in_spoil_unless(in, bits <= MOST_WHOLE_BITS);
        return bits;
    }
    const uint32_t bits = tit_in_read_u32(in, &fraction);
    const uint32_t exponent = tit_in_read(in, 4U) + 1U;
    const uint32_t mantissa = bits - exponent - 1U; /* far too large if there are too few bits */
    tit_in_spoil_unless(in, exponent >= 2U && exponent <= 8U && mantissa >= 2U && mantissa <= 23U);
    return 0U;
}

/* Depths whose largest sample goes into 255 without rest, and those that are given as they are. */
static bool is_depth_exact(uint32_t depth) {
    return depth == 1U || depth == 2U || depth == 4U || (depth >= 8U && depth <= TIT_MOST_DEPTH);
}

/* Whether alpha can be spread over the range of deeper colours without rest. Shallow ones both fill 8 bits. */
static bool is_alpha_exact(uint32_t depth, uint32_t alpha_depth) {
    const uint32_t least = (depth < 8U) ? 8U : depth;
    return alpha_depth > 0U && alpha_depth <= least && ((1U << least) - 1U) % ((1U << alpha_depth) - 1U) == 0U;
}

static void read_extra(tit_in *in, uint32_t index, tit_picture_header *h) {
    static const tit_u32 shift_field = {.offset = {0U, 3U, 4U, 1U}, .bits = {0U, 0U, 0U, 3U}};
    static const tit_u32 filter_field = {.offset = {1U, 0U, 3U, 19U}, .bits = {0U, 2U, 4U, 8U}};
    uint32_t type = EXTRA_ALPHA;
    uint32_t depth = 8U;
    bool multiplied = false;
    if (!tit_in_flag(in)) {
        type = read_choice(in, EXTRA_TYPES);
        depth = read_depth(in);
        h->supported &= tit_in_read_u32(in, &shift_field) == 0U;
        skip_name(in);
        multiplied = type == EXTRA_ALPHA && tit_in_flag(in);
        if (type == EXTRA_SPOT) {
            tit_in_skip_halves(in, 4U);
        }
        if (type == EXTRA_FILTER_ARRAY) {
            tit_in_read_u32(in, &filter_field);
        }
    }
    h->supported &= depth > 0U && depth <= TIT_MOST_DEPTH;
    if (index < TIT_MAX_EXTRAS) {
        h->extra_depths[index] = (uint8_t)depth;
    }
    switch (type) {
    case EXTRA_ALPHA:
        h->supported &= is_depth_exact(depth);
        if (h->alpha == TIT_NO_ALPHA) {
            h->alpha = (int32_t)index;
            h->is_multiplied = multiplied;
        }
        h->supported &= multiplied == h->is_multiplied;
        break;
    case EXTRA_DEPTH:
    case EXTRA_SELECTION:
    case EXTRA_FILTER_ARRAY:
    case EXTRA_THERMAL:
    case EXTRA_OPTIONAL:
        break;
    default:
        h->supported = false;
        break;
    }
}

static tit_point read_point(tit_in *in) {
    static const tit_u32 field = {.offset = {0U, 524288U, 1048576U, 2097152U}, .bits = {19U, 19U, 20U, 21U}};
    const int32_t x = tit_unpack_signed(tit_in_read_u32(in, &field));
    return (tit_point){.x = x, .y = tit_unpack_signed(tit_in_read_u32(in, &field))};
}

/* The points that the numbers of the format stand for, by the numbers of H.273 that have them. */
static uint8_t name_primaries(uint32_t white, const tit_point *white_point, uint32_t primaries,
                              const tit_point rgb[3]) {
    enum { NAME_P3 = 12, NAME_DCI = 11 };
    static const tit_point d65 = {.x = 312700, .y = 329000};
    if (white == WHITE_DCI) {
        return (primaries == PRIMARIES_P3) ? NAME_DCI : TIT_UNKNOWN_COLOUR;
    }
    if (primaries == CUSTOM && (white == WHITE_D65 || white == CUSTOM)) {
        return tit_primaries_of((white == CUSTOM) ? white_point : &d65, rgb);
    }
    if (white != WHITE_D65) {
        return TIT_UNKNOWN_COLOUR;
    }
    return (primaries == PRIMARIES_P3) ? NAME_P3 : (uint8_t)primaries;
}

/* What the samples mean is told to the caller. It does not change them. */
static void read_colours(tit_in *in, tit_picture_header *h) {
    h->colours = 3U;
    h->is_srgb = true;
    h->primaries = TIT_SRGB_PRIMARIES;
    h->transfer = TIT_SRGB_TRANSFER;
    if (tit_in_flag(in)) {
        return;
    }
    h->has_profile = tit_in_flag(in);
    const uint32_t space = read_choice(in, SPACES);
    h->colours = (space == SPACE_GREY) ? 1U : 3U;
    h->supported &= space != SPACE_XYB;
    h->is_srgb = !h->has_profile && (space == SPACE_RGB || space == SPACE_GREY);
    h->primaries = TIT_UNKNOWN_COLOUR;
    h->transfer = TIT_UNKNOWN_COLOUR;
    if (h->has_profile) {
        return;
    }
    if (space != SPACE_XYB) {
        const uint32_t white = read_choice(in, WHITES);
        h->is_srgb &= white == WHITE_D65;
        const tit_point white_point = (white == CUSTOM) ? read_point(in) : (tit_point){0};
        uint32_t primaries = (white == WHITE_DCI) ? PRIMARIES_P3 : PRIMARIES_SRGB; /* grey has none */
        tit_point rgb[3] = {{0}};
        if (space != SPACE_GREY) {
            primaries = read_choice(in, PRIMARIES);
            h->is_srgb &= primaries == PRIMARIES_SRGB;
            for (uint32_t i = 0; primaries == CUSTOM && i < 3U; ++i) {
                rgb[i] = read_point(in);
            }
        }
        h->primaries = name_primaries(white, &white_point, primaries, rgb);
        const bool has_gamma = tit_in_flag(in);
        if (has_gamma) {
            const uint32_t gamma = tit_in_read(in, 24U);
            tit_in_spoil_unless(in, gamma > 0U && gamma <= MOST_GAMMA);
            h->transfer = tit_transfer_of_gamma(gamma);
        } else {
            h->transfer = (uint8_t)read_choice(in, CURVES);
        }
        h->is_srgb &= h->transfer == CURVE_SRGB;
        h->primaries = (space == SPACE_RGB || space == SPACE_GREY) ? h->primaries : TIT_UNKNOWN_COLOUR;
    }
    read_choice(in, INTENTS); /* how to bring the colours to a smaller range */
}

static void read_extra_fields(tit_in *in, tit_picture_header *h) {
    static const tit_u32 ticks = {.offset = {100U, 1000U, 1U, 1U}, .bits = {0U, 0U, 10U, 30U}};
    static const tit_u32 per_second = {.offset = {1U, 1001U, 1U, 1U}, .bits = {0U, 0U, 8U, 10U}};
    static const tit_u32 loops = {.offset = {0U, 0U, 0U, 0U}, .bits = {0U, 3U, 16U, 32U}};
    h->orientation = tit_in_read(in, 3U) + 1U;
    if (tit_in_flag(in)) { /* the size that it is meant to be shown at */
        uint32_t width;
        uint32_t height;
        read_size(in, &width, &height);
    }
    h->has_preview = tit_in_flag(in);
    if (h->has_preview) {
        read_preview_size(in, &h->preview_width, &h->preview_height);
        tit_in_spoil_unless(in, h->preview_width <= MOST_PREVIEW && h->preview_height <= MOST_PREVIEW);
    }
    h->has_animation = tit_in_flag(in);
    if (h->has_animation) {
        tit_in_read_u32(in, &ticks);
        tit_in_read_u32(in, &per_second);
        tit_in_read_u32(in, &loops);
        h->has_timecodes = tit_in_flag(in);
        h->supported = false;
    }
}

/* What a decoder needs for XYB and for making pictures larger. */
static void skip_transform_data(tit_in *in, bool is_xyb) {
    static const uint16_t numbers[3] = {15, 55, 210};
    if (tit_in_flag(in)) {
        return;
    }
    if (is_xyb && !tit_in_flag(in)) {
        tit_in_skip_halves(in, 16U);
    }
    const uint32_t kinds = tit_in_read(in, 3U);
    for (uint32_t i = 0; i < 3U; ++i) {
        if ((kinds >> i & 1U) != 0U) {
            tit_in_skip_halves(in, numbers[i]);
        }
    }
}

/* Zero may come with a minus. */
static uint32_t without_minus(uint32_t half) {
    return (half == HALF_MINUS_ZERO) ? 0U : half;
}

static void read_brightness(tit_in *in) {
    if (tit_in_flag(in)) {
        return;
    }
    const uint32_t most = tit_in_read(in, 16U);
    const uint32_t least = without_minus(tit_in_read(in, 16U));
    const bool is_share = tit_in_flag(in);
    const uint32_t linear_below = without_minus(tit_in_read(in, 16U));
    tit_in_spoil_unless(in, most > 0U && most < HALF_INFINITE && least <= most &&
                                linear_below < (is_share ? HALF_ONE + 1U : HALF_INFINITE));
}

static void read_metadata(tit_in *in, tit_picture_header *h) {
    static const tit_u32 extras_field = {.offset = {0U, 1U, 2U, 1U}, .bits = {0U, 0U, 4U, 12U}};
    h->is_xyb = true;
    if (tit_in_flag(in)) {
        h->supported = false;
        return;
    }
    const bool has_more = tit_in_flag(in);
    if (has_more) {
        read_extra_fields(in, h);
    }
    h->depth = read_depth(in);
    h->supported &= is_depth_exact(h->depth);
    tit_in_read(in, 1U); /* whether 16 bits are enough for all planes */
    h->extras = tit_in_read_u32(in, &extras_field);
    for (uint32_t i = 0; i < h->extras && !tit_in_failed(in); ++i) {
        read_extra(in, i, h);
    }
    h->is_xyb = tit_in_flag(in);
    h->supported &= !h->is_xyb && h->extras <= TIT_MAX_EXTRAS;
    if (h->supported && h->alpha != TIT_NO_ALPHA) {
        h->supported = is_alpha_exact(h->depth, h->extra_depths[h->alpha]);
    }
    read_colours(in, h);
    if (has_more) {
        read_brightness(in);
    }
    skip_extensions(in);
}

titellus_status tit_picture_header_read(tit_in *in, tit_picture_header *header) {
    tit_picture_header h = {
        .orientation = 1U,
        .depth = 8U,
        .colours = 3U,
        .alpha = TIT_NO_ALPHA,
        .is_srgb = true,
        .primaries = TIT_SRGB_PRIMARIES,
        .transfer = TIT_SRGB_TRANSFER,
        .supported = true,
    };
    const bool is_signed = tit_in_read(in, 16U) == SIGNATURE;
    if (!is_signed && !tit_in_failed(in)) {
        return TITELLUS_DAMAGED;
    }
    read_size(in, &h.width, &h.height);
    read_metadata(in, &h);
    skip_transform_data(in, h.is_xyb);
    if (tit_in_failed(in)) {
        return tit_in_fault(in);
    }
    if (h.width == 0U || h.height == 0U) {
        return TITELLUS_DAMAGED;
    }
    if ((uint64_t)h.width * h.height > MOST_PIXELS) {
        return TITELLUS_TOO_LARGE;
    }
    if (!h.has_profile && !tit_in_align(in)) {
        return TITELLUS_DAMAGED;
    }
    *header = h;
    return TITELLUS_OK;
}

static bool read_blend(tit_in *in, uint32_t extras, bool covers, tit_blend *blend) {
    static const tit_u32 mode_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 2U}};
    static const tit_u32 alpha_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 3U}};
    const uint32_t mode = tit_in_read_u32(in, &mode_field);
    if (mode > TIT_BLEND_MULTIPLY) {
        return false;
    }
    const bool uses_alpha = extras > 0U && (mode == TIT_BLEND_OVER || mode == TIT_BLEND_ADD_OVER);
    const uint32_t alpha = uses_alpha ? tit_in_read_u32(in, &alpha_field) : 0U;
    if (uses_alpha && alpha >= extras) {
        return false;
    }
    const bool clamps = (uses_alpha || mode == TIT_BLEND_MULTIPLY) && tit_in_flag(in);
    const uint32_t source = (mode != TIT_BLEND_REPLACE || !covers) ? tit_in_read(in, 2U) : 0U;
    *blend = (tit_blend){
        .mode = (uint8_t)mode,
        .alpha = (uint8_t)alpha,
        .clamps = clamps,
        .source = (uint8_t)source,
    };
    return true;
}

static bool read_passes(tit_in *in, tit_frame_header *f) {
    static const tit_u32 count_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 3U}};
    static const tit_u32 steps_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 1U}};
    static const tit_u32 last_field = {.offset = {0U, 1U, 2U, 0U}, .bits = {0U, 0U, 0U, 3U}};
    f->passes = tit_in_read_u32(in, &count_field);
    if (f->passes == 1U) {
        return true;
    }
    const uint32_t steps = tit_in_read_u32(in, &steps_field);
    if (steps >= f->passes) {
        return false;
    }
    tit_in_read(in, 2U * (f->passes - 1U)); /* shifts of coefficients */
    uint32_t shifts[4] = {0};
    for (uint32_t i = 0; i < steps; ++i) {
        shifts[i] = tit_in_read(in, 2U);
        if (i > 0U && shifts[i] >= shifts[i - 1U]) {
            return false;
        }
    }
    int8_t reached = 3;
    uint32_t pass = 0;
    for (uint32_t i = 0; i < steps; ++i) {
        const uint32_t last = tit_in_read_u32(in, &last_field);
        if (last >= f->passes || (i > 0U && last < pass)) {
            return false;
        }
        for (; pass < last; ++pass) {
            f->least_shift[pass] = reached;
        }
        reached = (int8_t)shifts[i];
        f->least_shift[pass++] = reached;
    }
    for (; pass < f->passes; ++pass) {
        f->least_shift[pass] = reached;
    }
    f->least_shift[f->passes - 1U] = 0;
    return true;
}

/* Filters that smooth the edges of blocks change samples, so frames with them are not lossless. */
static void read_filters(tit_in *in, tit_frame_header *f) {
    if (tit_in_flag(in)) {
        f->supported = false;
        return;
    }
    if (tit_in_flag(in)) {
        f->supported = false;
        if (tit_in_flag(in)) {
            tit_in_skip_halves(in, 6U);
        }
    }
    if (tit_in_read(in, 2U) > 0U) {
        f->supported = false;
        if (!f->modular && tit_in_flag(in)) {
            tit_in_skip_halves(in, 8U);
        }
        if (tit_in_flag(in)) {
            tit_in_skip_halves(in, 5U);
        }
        if (tit_in_flag(in)) {
            tit_in_skip_halves(in, f->modular ? 3U : 4U);
        }
        if (f->modular) {
            tit_in_skip_halves(in, 1U);
        }
    }
    skip_extensions(in);
}

/* What comes with colours, and only matters for the number of groups and to tell what is not supported. */
typedef struct colour_fields {
    uint32_t block_x; /* samples that share the coarsest chroma, in blocks */
    uint32_t block_y;
    uint32_t enlarged;
} colour_fields;

static void read_colour_fields(tit_in *in, const tit_picture_header *picture, tit_frame_header *f, colour_fields *c) {
    static const tit_u32 enlarged_field = {.offset = {1U, 2U, 4U, 8U}, .bits = {0U, 0U, 0U, 0U}};
    const uint64_t flags = tit_in_read_u64(in);
    const bool uses_low_frame = (flags & FLAG_LOW_FRAME) != 0U;
    f->has_patches = (flags & FLAG_PATCHES) != 0U;
    f->supported &= (flags & (FLAG_NOISE | FLAG_SPLINES | FLAG_LOW_FRAME)) == 0U;
    const bool is_ycbcr = !picture->is_xyb && tit_in_flag(in);
    f->supported &= !is_ycbcr;
    *c = (colour_fields){.block_x = 1U, .block_y = 1U, .enlarged = 1U};
    if (is_ycbcr && !uses_low_frame) {
        for (uint32_t i = 0; i < 3U; ++i) {
            const uint32_t mode = tit_in_read(in, 2U);
            c->block_x = (mode == 1U || mode == 2U) ? 2U : c->block_x;
            c->block_y = (mode == 1U || mode == 3U) ? 2U : c->block_y;
        }
    }
    if (!uses_low_frame) {
        c->enlarged = tit_in_read_u32(in, &enlarged_field);
        f->supported &= c->enlarged == 1U;
        for (uint32_t i = 0; i < picture->extras && !tit_in_failed(in); ++i) {
            f->supported &= tit_in_read_u32(in, &enlarged_field) == 1U;
        }
    }
    f->group_dim = f->modular ? 128U << tit_in_read(in, 2U) : 256U;
    if (!f->modular && picture->is_xyb) {
        tit_in_read(in, 6U);
    }
}

static int64_t sum(int32_t a, uint32_t b) {
    return (int64_t)a + b;
}

/* The frame comes with the size of what it is drawn on: the picture or its preview. */
static titellus_status read_place(tit_in *in, tit_frame_header *f) {
    static const tit_u32 field = {.offset = {0U, 256U, 2304U, 18688U}, .bits = {8U, 11U, 14U, 30U}};
    f->is_placed = tit_in_flag(in);
    if (!f->is_placed) {
        return TITELLUS_OK;
    }
    if (f->type != TIT_FRAME_REFERENCE) {
        f->left = tit_unpack_signed(tit_in_read_u32(in, &field));
        f->top = tit_unpack_signed(tit_in_read_u32(in, &field));
    }
    const uint32_t width = f->width;
    const uint32_t height = f->height;
    f->width = tit_in_read_u32(in, &field);
    f->height = tit_in_read_u32(in, &field);
    if (f->width == 0U || f->height == 0U) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
    }
    f->covers = f->left <= 0 && f->top <= 0 && sum(f->left, f->width) >= width && sum(f->top, f->height) >= height;
    return TITELLUS_OK;
}

static titellus_status read_blends(tit_guard *guard, tit_in *in, const tit_picture_header *picture,
                                   tit_frame_header *f) {
    f->blends = tit_guard_calloc(guard, (size_t)picture->extras + 1U, sizeof *f->blends);
    if (f->blends == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = 0; i <= picture->extras; ++i) {
        if (tit_in_failed(in)) {
            return tit_in_fault(in);
        }
        if (!read_blend(in, picture->extras, f->covers, &f->blends[i])) {
            return TITELLUS_DAMAGED;
        }
    }
    return TITELLUS_OK;
}

static titellus_status read_fields(tit_guard *guard, tit_in *in, const tit_picture_header *picture, tit_frame_header *f,
                                   colour_fields *c) {
    static const tit_u32 ticks = {.offset = {0U, 1U, 0U, 0U}, .bits = {0U, 0U, 8U, 32U}};
    f->type = (tit_frame_type)tit_in_read(in, 2U);
    f->modular = tit_in_flag(in);
    f->supported &= f->modular && f->type != TIT_FRAME_LOW_FREQUENCY;
    read_colour_fields(in, picture, f, c);
    if (f->type != TIT_FRAME_REFERENCE && !read_passes(in, f)) {
        return TITELLUS_DAMAGED;
    }
    const bool is_shown = f->type == TIT_FRAME_REGULAR || f->type == TIT_FRAME_SKIPPED_PROGRESS;
    titellus_status status = TITELLUS_OK;
    uint32_t ticks_shown = 0;
    if (f->type == TIT_FRAME_LOW_FREQUENCY) {
        const uint32_t level = tit_in_read(in, 2U) + 1U;
        f->width = tit_divide_up(f->width, 1U << (3U * level));
        f->height = tit_divide_up(f->height, 1U << (3U * level));
    } else {
        status = read_place(in, f);
    }
    if (status == TITELLUS_OK && is_shown) {
        status = read_blends(guard, in, picture, f);
        if (picture->has_animation) {
            ticks_shown = tit_in_read_u32(in, &ticks);
            tit_in_read(in, picture->has_timecodes ? 32U : 0U);
        }
        f->is_last = tit_in_flag(in);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    if (f->type != TIT_FRAME_LOW_FREQUENCY && !f->is_last) {
        f->slot = tit_in_read(in, 2U);
        f->is_kept = ticks_shown == 0U || f->slot != 0U;
        const bool may_choose =
            f->type == TIT_FRAME_REFERENCE || (f->is_kept && f->covers && f->blends[0].mode == TIT_BLEND_REPLACE);
        f->keeps_itself = may_choose && tit_in_flag(in);
    }
    if (f->type == TIT_FRAME_REFERENCE && !f->keeps_itself &&
        (f->width != picture->width || f->height != picture->height)) {
        return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
    }
    skip_name(in);
    read_filters(in, f);
    skip_extensions(in);
    return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_OK;
}

static void count_groups(tit_frame_header *f, const colour_fields *c) {
    const uint32_t width = tit_divide_up(f->width, c->enlarged);
    const uint32_t height = tit_divide_up(f->height, c->enlarged);
    f->columns = tit_divide_up(width, f->group_dim);
    f->rows = tit_divide_up(height, f->group_dim);
    f->low_columns = tit_divide_up(tit_divide_up(width, BLOCK * c->block_x) * c->block_x, f->group_dim);
    f->low_rows = tit_divide_up(tit_divide_up(height, BLOCK * c->block_y) * c->block_y, f->group_dim);
}

/* Which place a number has in a list of what is not used yet, by sums over ranges of powers of two. */
static uint32_t take_unused(uint32_t *unused, uint32_t size, uint32_t rank) {
    uint32_t at = 0;
    for (uint32_t step = size; step > 0U; step /= 2U) {
        if (at + step <= size && unused[at + step] <= rank) {
            at += step;
            rank -= unused[at];
        }
    }
    for (uint32_t i = at + 1U; i <= size; i += i & (0U - i)) {
        unused[i] -= 1U;
    }
    return at;
}

/* The order is written as the rank of each section among those that are left. */
static titellus_status read_order(tit_guard *guard, tit_in *in, uint32_t count, uint32_t *order) {
    uint32_t size = 1U;
    while (size < count) {
        size *= 2U;
    }
    uint32_t *unused = tit_guard_calloc(guard, (size_t)size + 1U, sizeof *unused);
    tit_codes codes;
    if (unused == NULL) {
        return tit_guard_status(guard);
    }
    titellus_status status = tit_codes_read(guard, in, PERMUTATION_CONTEXTS, &codes);
    if (status != TITELLUS_OK) {
        tit_guard_free(guard, unused);
        return status;
    }
    for (uint32_t i = 1; i <= size; ++i) {
        unused[i] += (i <= count) ? 1U : 0U;
        const uint32_t next = i + (i & (0U - i));
        if (next <= size) {
            unused[next] += unused[i];
        }
    }
    tit_symbols symbols;
    status = tit_symbols_open(guard, &codes, in, 0U, (uint64_t)count + 1U, false, &symbols);
    uint32_t before = count;
    uint32_t listed = 0;
    for (uint32_t i = 0; i <= count && status == TITELLUS_OK; ++i) {
        uint32_t rank = 0;
        if (i <= listed) {
            const uint32_t width = (before == 0U) ? 0U : 32U - (uint32_t)__builtin_clz(before);
            rank = tit_symbols_read(&symbols, (width < PERMUTATION_CONTEXTS) ? width : PERMUTATION_CONTEXTS - 1U, in);
            if (rank > ((i == 0U) ? count : count - i)) {
                status = TITELLUS_DAMAGED;
                break;
            }
            before = (i == 0U) ? 0U : rank;
        }
        if (i == 0U) {
            listed = rank;
        } else {
            order[i - 1U] = take_unused(unused, size, rank);
        }
    }
    if (status == TITELLUS_OK && !tit_symbols_ended(&symbols)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    tit_codes_close(guard, &codes);
    tit_guard_free(guard, unused);
    return status;
}

static titellus_status read_sections(tit_guard *guard, tit_in *in, const uint8_t *data, tit_frame_header *f,
                                     uint64_t *at) {
    static const tit_u32 field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};
    const uint64_t groups = (uint64_t)f->columns * f->rows;
    const uint64_t count =
        (groups == 1U && f->passes == 1U) ? 1U : 2U + (uint64_t)f->low_columns * f->low_rows + groups * f->passes;
    if (count > MOST_SECTIONS) {
        return TITELLUS_TOO_LARGE;
    }
    if (count * LEAST_ENTRY_BITS / 8U > (uint64_t)(in->end - in->at) + sizeof in->bits) {
        return TITELLUS_CUT_OFF;
    }
    f->section_count = (uint32_t)count;
    f->sections = tit_guard_alloc(guard, f->section_count, sizeof *f->sections);
    uint32_t *order = NULL;
    titellus_status status = (f->sections == NULL) ? tit_guard_status(guard) : TITELLUS_OK;
    if (status == TITELLUS_OK && tit_in_flag(in)) {
        order = tit_guard_alloc(guard, f->section_count, sizeof *order);
        status = (order == NULL) ? tit_guard_status(guard) : read_order(guard, in, f->section_count, order);
    }
    tit_frame_section *stored = f->sections;
    if (order != NULL && status == TITELLUS_OK) {
        stored = tit_guard_alloc(guard, f->section_count, sizeof *stored);
        status = (stored == NULL) ? tit_guard_status(guard) : TITELLUS_OK;
    }
    if (status == TITELLUS_OK && !tit_in_align(in)) {
        status = TITELLUS_DAMAGED;
    }
    uint64_t offset = 0;
    for (uint32_t i = 0; status == TITELLUS_OK && i < f->section_count; ++i) {
        stored[i] = (tit_frame_section){.at = offset, .size = tit_in_read_u32(in, &field)};
        offset += stored[i].size;
    }
    if (status == TITELLUS_OK && !tit_in_align(in)) {
        status = TITELLUS_DAMAGED;
    }
    const uint64_t start = (uint64_t)(tit_in_place(in) - data);
    for (uint32_t i = 0; status == TITELLUS_OK && i < f->section_count; ++i) {
        f->sections[i] = (order != NULL) ? stored[order[i]] : stored[i];
    }
    for (uint32_t i = 0; status == TITELLUS_OK && i < f->section_count; ++i) {
        f->sections[i].at += start;
    }
    if (stored != f->sections) {
        tit_guard_free(guard, stored);
    }
    tit_guard_free(guard, order);
    *at = start + offset;
    return tit_in_failed(in) ? tit_in_fault(in) : status;
}

titellus_status tit_frame_header_read(tit_guard *guard, const tit_picture_header *picture, const uint8_t *data,
                                      size_t size, uint64_t *at, bool is_preview, tit_frame_header *frame) {
    *frame = (tit_frame_header){0};
    if (*at >= size) {
        return TITELLUS_CUT_OFF;
    }
    tit_in in = tit_in_open(data + *at, size - (size_t)*at);
    tit_frame_header f = {
        .supported = true,
        .group_dim = 256U,
        .passes = 1U,
        .width = is_preview ? picture->preview_width : picture->width,
        .height = is_preview ? picture->preview_height : picture->height,
        .covers = true,
    };
    colour_fields colours = {.block_x = 1U, .block_y = 1U, .enlarged = 1U};
    titellus_status status = TITELLUS_OK;
    if (tit_in_flag(&in)) {
        f.is_last = true;
        f.supported = false;
    } else {
        status = read_fields(guard, &in, picture, &f, &colours);
    }
    if (status == TITELLUS_OK) {
        count_groups(&f, &colours);
        status = read_sections(guard, &in, data, &f, at);
    }
    if (status == TITELLUS_DAMAGED && tit_in_failed(&in)) {
        status = tit_in_fault(&in); /* zeros behind the end look like faults */
    }
    if (status != TITELLUS_OK) {
        tit_frame_header_close(guard, &f);
        return status;
    }
    *frame = f;
    return TITELLUS_OK;
}

void tit_frame_header_close(tit_guard *guard, tit_frame_header *frame) {
    tit_guard_free(guard, frame->blends);
    tit_guard_free(guard, frame->sections);
    *frame = (tit_frame_header){0};
}
