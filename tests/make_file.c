#include "make_file.h"

#include <string.h>

#include "make_planes.h"
#include "memory.h"
#include "read_header.h"

#include "check.h"

enum {
    MOST_EXTRAS = 3,
    MOST_COLOUR_PLANES = 3,
    MOST_PLANES = MOST_COLOUR_PLANES + MOST_EXTRAS,
    MOST_FRAMES = 6,
    MOST_PASSES = 4,
    MOST_SOURCES = 5,
    MOST_PLACES = 12,
    LOW_SHIFT = 3,
    QUANT_STREAMS = 17,
    BLOCK = 8,
    MOST_MULTIPLIED = 1 << 20,
};

/* Samples of a frame, or of the picture. */
typedef struct canvas {
    uint32_t width;
    uint32_t height;
    make_plane planes[MOST_PLANES];
    bool is_there;
    bool is_raw; /* kept before blending, for patches only */
} canvas;

typedef struct frame_plan {
    uint32_t type;
    uint32_t left_packed;
    uint32_t top_packed;
    int32_t left;
    int32_t top;
    uint32_t width;
    uint32_t height;
    bool has_crop;
    bool covers;
    bool is_last;
    bool keeps_itself;
    bool has_patches;
    uint32_t slot;
    uint32_t group_shift;
    bool is_photo; /* written as this library writes photographs */
    bool is_drawing; /* or as it writes drawings, with a palette in each group */
    uint32_t passes;
    uint32_t steps;
    uint32_t step_shifts[MOST_PASSES];
    uint32_t step_last[MOST_PASSES];
    int32_t least_shift[MOST_PASSES];
    tit_blend blends[1 + MOST_EXTRAS];
    tit_bits patches;
} frame_plan;

typedef struct file_maker {
    maker m;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t colours;
    uint32_t extras;
    int32_t alpha;
    uint32_t orientation;
    bool has_profile;
    uint32_t types[MOST_EXTRAS];
    bool is_multiplied; /* what is weighted by an alpha, which a plane of another type is not */
    uint32_t depths[MOST_EXTRAS];
    uint32_t preview_width;
    uint32_t preview_height;
    canvas slots[TIT_SLOTS];
    canvas shown;
    bool is_exact;
    bool is_page; /* like the files of this library's writer: sheets, and a last frame of few colours with patches */
    bool is_photo; /* large enough for several groups, all in the way of this library */
    bool is_drawing;
    bool is_learned; /* and has a tree with many leaves */
    bool is_large; /* which has thousands */
    bool is_steepest; /* and grey, with a tree that asks for the steepest slope there is */
    bool is_simple; /* one frame of bytes, neither turned nor cut to a part */
    bool is_wild; /* a page whose patches may add up to more than a byte holds */
    tit_bits out;
} file_maker;

static uint32_t plane_count(const file_maker *f) {
    return f->colours + f->extras;
}

static int32_t full_of(const file_maker *f, uint32_t plane) {
    const uint32_t depth = (plane < f->colours) ? f->depth : f->depths[plane - f->colours];
    return (int32_t)(1U << depth) - 1;
}

static canvas canvas_new(file_maker *f, uint32_t width, uint32_t height) {
    canvas c = {.width = width, .height = height, .is_there = true};
    for (uint32_t i = 0; i < plane_count(f); ++i) {
        c.planes[i] = make_plane_new(&f->m, width, height);
    }
    return c;
}

/* Fills a plane with one of some simple patterns. */
static void draw_plane(file_maker *f, make_plane *p, int32_t full, bool only_ends, bool is_signed) {
    maker *m = &f->m;
    const uint32_t kind = make_pick(m, 5U);
    const uint32_t a = 1U + make_pick(m, 9U);
    const uint32_t b = 1U + make_pick(m, 9U);
    const uint32_t c = make_pick(m, 256U);
    const uint32_t few = 1U + make_pick(m, 6U);
    for (uint32_t y = 0; y < p->height; ++y) {
        for (uint32_t x = 0; x < p->width; ++x) {
            uint32_t v = c;
            switch (kind) {
            case 0:
                v = (x * a + y * b + c) >> 2U;
                break;
            case 1:
                v = (x / a / 2U ^ y / b / 2U) * 37U + c;
                break;
            case 2:
                v = make_pick(m, 256U);
                break;
            case 3:
                v = make_pick(m, few) * 41U + c;
                break;
            default:
                v = ((x / 5U & y / 6U) != 0U) ? c : 0U;
                break;
            }
            int32_t s = (int32_t)(v & (uint32_t)full);
            s = only_ends ? (((v & 64U) != 0U) ? full : 0) : s;
            p->data[(size_t)y * p->width + x] = (is_signed && (v & 2U) != 0U) ? -s : s;
        }
    }
}

/* Keeps what a page shows in the middle of the range, and what is added to it small. */
static void calm_plane(make_plane *p, bool is_sheet) {
    for (size_t i = 0; i < (size_t)p->width * p->height; ++i) {
        p->data[i] = is_sheet ? p->data[i] % 21 : 100 + p->data[i] % 56;
    }
}

/* Samples far beyond what the depth of the picture asks for, which count until the picture is shown. */
static void stretch_plane(make_plane *p, int32_t times) {
    for (size_t i = 0; i < (size_t)p->width * p->height; ++i) {
        p->data[i] *= times;
    }
}

/*
 * Samples that jump between two ends, where the weighted guess misses by up to 32 times their size, in eighths. That is
 * more than lanes allow, or a little less.
 */
static void shake_planes(file_maker *f, canvas *c) {
    const int32_t size = make_chance(&f->m, 2U) ? 340 : 300 + (int32_t)make_pick(&f->m, 211U);
    for (uint32_t i = 0; i < f->colours; ++i) {
        for (size_t k = 0; k < (size_t)c->planes[i].width * c->planes[i].height; ++k) {
            c->planes[i].data[k] = make_chance(&f->m, 2U) ? size : -size;
        }
    }
}

static canvas draw_canvas(file_maker *f, uint32_t width, uint32_t height, bool is_signed) {
    canvas c = canvas_new(f, width, height);
    maker *m = &f->m;
    const bool alike = make_chance(m, 3U);
    const bool only_ends = make_chance(m, 5U);
    for (uint32_t i = 0; i < plane_count(f); ++i) {
        const int32_t full = full_of(f, i);
        const bool is_alpha = i >= f->colours && !make_chance(m, 12U);
        if ((alike || f->is_page) && i > 0U && i < f->colours) {
            memcpy(c.planes[i].data, c.planes[0].data, (size_t)width * height * sizeof(int32_t));
        } else {
            draw_plane(f, &c.planes[i], full, only_ends || is_alpha, is_signed && !is_alpha);
        }
    }
    return c;
}

/* Division that notes when there is a rest. */
static int32_t divide(file_maker *f, int64_t a, int64_t b) {
    f->is_exact = f->is_exact && a % b == 0;
    return (int32_t)(a / b);
}

/* Products of samples this large are refused by the reader, since not all readers agree on them. */
static void note_size(file_maker *f, int32_t v) {
    f->is_exact = f->is_exact && v >= -MOST_MULTIPLIED && v <= MOST_MULTIPLIED;
}

static int64_t limit(int64_t v, int64_t full, bool clamps) {
    return !clamps ? v : (v < 0) ? 0 : (v > full) ? full : v;
}

/* What one plane shows after new samples were put on old ones. */
static int32_t mix(file_maker *f, tit_blend b, uint32_t plane, const int32_t *new, const int32_t *old) {
    const uint32_t alpha = f->colours + b.alpha;
    const int32_t *above = new;
    const int32_t *below = old;
    tit_blend_mode mode = (tit_blend_mode)b.mode;
    if (mode == TIT_BLEND_UNDER || mode == TIT_BLEND_ADD_UNDER) {
        above = old;
        below = new;
        mode = (mode == TIT_BLEND_UNDER) ? TIT_BLEND_OVER : TIT_BLEND_ADD_OVER;
    }
    if (f->alpha == TIT_NO_ALPHA && (mode == TIT_BLEND_OVER || mode == TIT_BLEND_ADD_OVER)) {
        mode = (mode == TIT_BLEND_OVER) ? TIT_BLEND_REPLACE : TIT_BLEND_ADD;
        above = new;
        below = old;
    }
    if (mode == TIT_BLEND_MULTIPLY || mode == TIT_BLEND_OVER || mode == TIT_BLEND_ADD_OVER) {
        note_size(f, new[plane]);
        note_size(f, old[plane]);
    }
    if (mode == TIT_BLEND_OVER || mode == TIT_BLEND_ADD_OVER) {
        note_size(f, new[alpha]);
        note_size(f, old[alpha]);
    }
    switch (mode) {
    case TIT_BLEND_REPLACE:
        return new[plane];
    case TIT_BLEND_ADD:
        return old[plane] + new[plane];
    case TIT_BLEND_MULTIPLY:
        return divide(f, old[plane] * limit(new[plane], full_of(f, plane), b.clamps), full_of(f, plane));
    case TIT_BLEND_OVER:
    case TIT_BLEND_ADD_OVER:
        break;
    default:
        return old[plane];
    }
    const int64_t full = full_of(f, alpha);
    const int64_t a = limit(above[alpha], full, b.clamps);
    if (mode == TIT_BLEND_ADD_OVER) {
        return (plane == alpha) ? below[alpha] : below[plane] + divide(f, above[plane] * a, full);
    }
    const int64_t seen = a * full + below[alpha] * (full - a);
    if (plane == alpha) {
        return divide(f, seen, full);
    }
    if (f->is_multiplied && f->types[b.alpha] == 0U) {
        return divide(f, above[plane] * full + below[plane] * (full - a), full);
    }
    return (seen <= 0) ? 0
                       : divide(f, above[plane] * a * full + (int64_t)below[plane] * below[alpha] * (full - a), seen);
}

/* Puts a part of one canvas on another; what lies outside of the target is left out. */
static void put_on(file_maker *f, const canvas *from, uint32_t from_left, uint32_t from_top, uint32_t width,
                   uint32_t height, canvas *to, int32_t left, int32_t top, const tit_blend *blends) {
    const uint32_t planes = plane_count(f);
    for (uint32_t i = 0; i < width * height; ++i) {
        const int64_t x = (int64_t)left + i % width;
        const int64_t y = (int64_t)top + i / width;
        if (x < 0 || y < 0 || x >= to->width || y >= to->height) {
            continue;
        }
        int32_t new[MOST_PLANES];
        int32_t old[MOST_PLANES];
        const size_t source = (size_t)(from_top + i / width) * from->width + from_left + i % width;
        const size_t target = (size_t)y * to->width + (size_t)x;
        for (uint32_t k = 0; k < planes; ++k) {
            new[k] = from->planes[k].data[source];
            old[k] = to->planes[k].data[target];
        }
        const bool is_over =
            f->alpha != TIT_NO_ALPHA && (blends[0].mode == TIT_BLEND_OVER || blends[0].mode == TIT_BLEND_UNDER);
        for (uint32_t k = 0; k < planes; ++k) {
            const bool with_colours = k < f->colours || (is_over && k == f->colours + blends[0].alpha);
            to->planes[k].data[target] = mix(f, with_colours ? blends[0] : blends[k - f->colours + 1U], k, new, old);
        }
    }
}

static tit_blend pick_blend(file_maker *f, uint32_t modes) {
    tit_blend b = {.mode = (uint8_t)make_pick(&f->m, modes)};
    const bool is_weighted = b.mode != TIT_BLEND_REPLACE && b.mode != TIT_BLEND_ADD && b.mode != TIT_BLEND_KEEP &&
                             b.mode != TIT_BLEND_MULTIPLY;
    b.alpha = (is_weighted && f->extras > 0U) ? (uint8_t)make_pick(&f->m, f->extras) : 0U;
    b.clamps = (b.mode == TIT_BLEND_MULTIPLY || is_weighted) && make_chance(&f->m, 2U);
    return b;
}

/* Writes the blends of one patch, and gives them back. They stay as they are when they are to be repeated. */
static void add_patch_blends(file_maker *f, make_numbers *list, bool repeats, tit_blend *blends) {
    static const uint8_t numbers[8] = {[TIT_BLEND_KEEP] = 0,     [TIT_BLEND_REPLACE] = 1,  [TIT_BLEND_ADD] = 2,
                                       [TIT_BLEND_MULTIPLY] = 3, [TIT_BLEND_OVER] = 4,     [TIT_BLEND_UNDER] = 5,
                                       [TIT_BLEND_ADD_OVER] = 6, [TIT_BLEND_ADD_UNDER] = 7};
    maker *m = &f->m;
    for (uint32_t i = 0; i <= f->extras; ++i) {
        blends[i] = repeats ? blends[i] : pick_blend(f, 8U);
        if (f->is_page && !repeats) {
            blends[i] = (tit_blend){.mode = make_chance(m, 8U) ? TIT_BLEND_REPLACE : TIT_BLEND_ADD};
        }
        if (f->extras == 0U && numbers[blends[i].mode] >= 4U) {
            blends[i].mode = TIT_BLEND_ADD;
            blends[i].clamps = false;
        }
        const uint32_t number = numbers[blends[i].mode];
        make_add(m, list, 5U, number);
        if (number >= 4U && f->extras > 1U) {
            make_add(m, list, 8U, blends[i].alpha);
        }
        if (number >= 3U) {
            make_add(m, list, 9U, blends[i].clamps ? 1U : 0U);
        }
    }
}

/* Puts patches from the frames that are kept for them on a canvas, and writes their list. */
static void make_patches(file_maker *f, frame_plan *plan, canvas *onto) {
    maker *m = &f->m;
    uint32_t slots[TIT_SLOTS];
    uint32_t usable = 0;
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        if (f->slots[i].is_there && f->slots[i].is_raw) {
            slots[usable++] = i;
        }
    }
    if (usable == 0U || make_chance(m, 6U)) {
        return;
    }
    plan->has_patches = true;
    make_numbers list = {0};
    const uint32_t sources = make_pick(m, MOST_SOURCES);
    make_add(m, &list, 0U, sources);
    const bool are_alike = make_chance(m, 3U); /* then a code may have a single token for all modes */
    tit_blend blends[1 + MOST_EXTRAS];
    for (uint32_t i = 0; i < sources; ++i) {
        const uint32_t slot = slots[make_pick(m, usable)];
        const canvas *from = &f->slots[slot];
        const uint32_t width = 1U + make_pick(m, (from->width < onto->width) ? from->width : onto->width);
        const uint32_t height = 1U + make_pick(m, (from->height < onto->height) ? from->height : onto->height);
        const uint32_t left = make_pick(m, from->width - width + 1U);
        const uint32_t top = make_pick(m, from->height - height + 1U);
        const uint32_t places = 1U + make_pick(m, MOST_PLACES);
        make_add(m, &list, 1U, slot);
        make_add(m, &list, 3U, left);
        make_add(m, &list, 3U, top);
        make_add(m, &list, 2U, width - 1U);
        make_add(m, &list, 2U, height - 1U);
        make_add(m, &list, 7U, places - 1U);
        uint32_t x = 0;
        uint32_t y = 0;
        for (uint32_t k = 0; k < places; ++k) {
            const uint32_t to_x = make_pick(m, onto->width - width + 1U);
            const uint32_t to_y = make_pick(m, onto->height - height + 1U);
            make_add(m, &list, (k == 0U) ? 4U : 6U, (k == 0U) ? to_x : tit_pack_signed((int32_t)(to_x - x)));
            make_add(m, &list, (k == 0U) ? 4U : 6U, (k == 0U) ? to_y : tit_pack_signed((int32_t)(to_y - y)));
            x = to_x;
            y = to_y;
            add_patch_blends(f, &list, are_alike && i + k > 0U, blends);
            put_on(f, from, left, top, width, height, onto, (int32_t)x, (int32_t)y, blends);
        }
    }
    make_put_numbers(m, &plan->patches, &list, 10U);
}

/* Which planes come with each pass: all of them at the latest with the last one. */
static void pick_passes(maker *m, frame_plan *p) {
    p->passes = make_chance(m, 3U) ? 1U + make_pick(m, MOST_PASSES) : 1U;
    p->steps = (p->passes > 1U) ? make_pick(m, (p->passes < 3U) ? p->passes : 3U) : 0U;
    uint32_t shift = 4U;
    uint32_t pass = 0;
    int32_t reached = LOW_SHIFT;
    for (uint32_t i = 0; i < p->steps; ++i) {
        const uint32_t left = p->steps - 1U - i;
        shift = left + make_pick(m, shift - left);
        p->step_shifts[i] = shift;
        p->step_last[i] = pass + make_pick(m, p->passes - left - pass);
        for (; pass < p->step_last[i]; ++pass) {
            p->least_shift[pass] = reached;
        }
        reached = (int32_t)shift;
        p->least_shift[pass++] = reached;
    }
    for (; pass < p->passes; ++pass) {
        p->least_shift[pass] = reached;
    }
    p->least_shift[p->passes - 1U] = 0;
}

static void put_blend(file_maker *f, tit_bits *w, const frame_plan *p, tit_blend b) {
    static const tit_u32 mode_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 2U}};
    static const tit_u32 alpha_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 3U}};
    maker *m = &f->m;
    make_put_u32(m, w, &mode_field, b.mode);
    const bool is_weighted = f->extras > 0U && (b.mode == TIT_BLEND_OVER || b.mode == TIT_BLEND_ADD_OVER);
    if (is_weighted) {
        make_put_u32(m, w, &alpha_field, b.alpha);
    }
    if (is_weighted || b.mode == TIT_BLEND_MULTIPLY) {
        make_put(m, w, b.clamps ? 1U : 0U, 1U);
    }
    if (b.mode != TIT_BLEND_REPLACE || !p->covers) {
        make_put(m, w, b.source, 2U);
    }
}

static void put_passes(maker *m, tit_bits *w, const frame_plan *p) {
    static const tit_u32 count_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 3U}};
    static const tit_u32 steps_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 1U}};
    static const tit_u32 last_field = {.offset = {0U, 1U, 2U, 0U}, .bits = {0U, 0U, 0U, 3U}};
    make_put_u32(m, w, &count_field, p->passes);
    if (p->passes == 1U) {
        return;
    }
    make_put_u32(m, w, &steps_field, p->steps);
    for (uint32_t i = 0; i + 1U < p->passes; ++i) {
        make_put(m, w, make_pick(m, 4U), 2U);
    }
    for (uint32_t i = 0; i < p->steps; ++i) {
        make_put(m, w, p->step_shifts[i], 2U);
    }
    for (uint32_t i = 0; i < p->steps; ++i) {
        make_put_u32(m, w, &last_field, p->step_last[i]);
    }
}

static void put_name(maker *m, tit_bits *w) {
    static const tit_u32 field = {.offset = {0U, 0U, 16U, 48U}, .bits = {0U, 4U, 5U, 10U}};
    const uint32_t length = make_chance(m, 8U) ? make_pick(m, 40U) : 0U;
    make_put_u32(m, w, &field, length);
    for (uint32_t i = 0; i < length; ++i) {
        make_put(m, w, 'a' + make_pick(m, 26U), 8U);
    }
}

static void put_extensions(maker *m, tit_bits *w) {
    if (!make_chance(m, 10U)) {
        make_put_u64(m, w, 0U);
        return;
    }
    const uint32_t bits = make_pick(m, 60U);
    make_put_u64(m, w, 4U);
    make_put_u64(m, w, bits);
    for (uint32_t i = 0; i < bits; ++i) {
        make_put(m, w, make_pick(m, 2U), 1U);
    }
}

static void put_frame_header(file_maker *f, const frame_plan *p) {
    static const tit_u32 place_field = {.offset = {0U, 256U, 2304U, 18688U}, .bits = {8U, 11U, 14U, 30U}};
    maker *m = &f->m;
    tit_bits *w = &f->out;
    make_put(m, w, 0U, 1U);
    make_put(m, w, p->type, 2U);
    make_put(m, w, 1U, 1U); /* modular */
    make_put_u64(m, w, p->has_patches ? 2U : 0U);
    make_put(m, w, 0U, 1U);
    make_put(m, w, 0U, 2U * (1U + f->extras)); /* not enlarged */
    make_put(m, w, p->group_shift, 2U);
    if (p->type != TIT_FRAME_REFERENCE) {
        put_passes(m, w, p);
    }
    make_put(m, w, p->has_crop ? 1U : 0U, 1U);
    if (p->has_crop) {
        if (p->type != TIT_FRAME_REFERENCE) {
            make_put_u32(m, w, &place_field, tit_pack_signed(p->left));
            make_put_u32(m, w, &place_field, tit_pack_signed(p->top));
        }
        make_put_u32(m, w, &place_field, p->width);
        make_put_u32(m, w, &place_field, p->height);
    }
    if (p->type != TIT_FRAME_REFERENCE) {
        for (uint32_t i = 0; i <= f->extras; ++i) {
            put_blend(f, w, p, p->blends[i]);
        }
        make_put(m, w, p->is_last ? 1U : 0U, 1U);
    }
    if (!p->is_last) {
        make_put(m, w, p->slot, 2U);
        if (p->type == TIT_FRAME_REFERENCE || (p->covers && p->blends[0].mode == TIT_BLEND_REPLACE)) {
            make_put(m, w, p->keeps_itself ? 1U : 0U, 1U);
        }
    }
    put_name(m, w);
    make_put(m, w, 0U, 4U); /* no filters */
    make_put_u64(m, w, 0U); /* nor extensions for them, which libjxl confuses with those of the frame */
    put_extensions(m, w);
}

/* The order of the sections, as the rank of each among those that are left. */
static void put_order(maker *m, tit_bits *w, uint32_t count, uint32_t *order) {
    make_numbers list = {0};
    uint32_t *left = make_alloc(m, count, sizeof *left);
    uint32_t *ranks = make_alloc(m, count, sizeof *ranks);
    const uint32_t shuffled = make_pick(m, count + 1U);
    uint32_t listed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        left[i] = i;
    }
    for (uint32_t i = 0; i < count; ++i) {
        ranks[i] = (i < shuffled) ? make_pick(m, count - i) : 0U;
        order[i] = left[ranks[i]];
        memmove(left + ranks[i], left + ranks[i] + 1U, (count - i - ranks[i] - 1U) * sizeof *left);
        listed = (ranks[i] != 0U) ? i + 1U : listed;
    }
    uint32_t before = count;
    for (uint32_t i = 0; i <= listed; ++i) {
        const uint32_t value = (i == 0U) ? listed : ranks[i - 1U];
        const uint32_t width = (before == 0U) ? 0U : 32U - (uint32_t)__builtin_clz(before);
        make_add(m, &list, (width < 7U) ? width : 7U, value);
        before = (i == 0U) ? 0U : value;
    }
    make_put_numbers(m, w, &list, 8U);
}

static void put_sections(maker *m, tit_bits *w, tit_bits *sections, uint32_t count) {
    static const tit_u32 size_field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};
    uint32_t *order = make_alloc(m, count, sizeof *order); /* where each section stands */
    uint32_t *stored = make_alloc(m, count, sizeof *stored);
    const bool shuffles = make_chance(m, 4U);
    for (uint32_t i = 0; i < count; ++i) {
        order[i] = i;
        CHECK(tit_bits_reserve(&sections[i], TIT_BITS_SLACK));
        tit_align(&sections[i]);
    }
    make_put(m, w, shuffles ? 1U : 0U, 1U);
    if (shuffles) {
        put_order(m, w, count, order);
    }
    for (uint32_t i = 0; i < count; ++i) {
        stored[order[i]] = i;
    }
    CHECK(tit_bits_reserve(w, TIT_BITS_SLACK));
    tit_align(w);
    for (uint32_t i = 0; i < count; ++i) {
        make_put_u32(m, w, &size_field, (uint32_t)sections[stored[i]].len);
    }
    tit_align(w);
    for (uint32_t i = 0; i < count; ++i) {
        make_append(m, w, &sections[stored[i]]);
        tit_drop(sections[stored[i]].data);
        sections[stored[i]].data = NULL;
    }
}

typedef struct group_part {
    uint32_t left;
    uint32_t top;
    uint32_t dim;
    int32_t least; /* halvings of the planes that belong to it */
    int32_t most;
} group_part;

/* Cuts the parts of the planes that a section holds out of those that the frame's first section leaves. */
static make_stream *cut_stream(maker *m, const make_planes *planes, uint32_t from, group_part g, uint32_t number) {
    make_stream *s = make_alloc(m, 1U, sizeof *s);
    s->number = number;
    s->is_empty = true;
    for (uint32_t i = from; i < planes->count; ++i) {
        const make_plane *p = &planes->items[i];
        const int32_t shift = (p->shift_x < p->shift_y) ? p->shift_x : p->shift_y;
        if (shift < g.least || shift > g.most) {
            continue;
        }
        const make_plane part =
            make_plane_cut(m, p, g.left >> p->shift_x, g.top >> p->shift_y, g.dim >> p->shift_x, g.dim >> p->shift_y);
        if (part.width > 0U && part.height > 0U) {
            s->planes.items[s->planes.count++] = part;
            s->is_empty = false;
        }
    }
    return s;
}

static uint32_t divide_up(uint32_t a, uint32_t b) {
    return (a + b - 1U) / b;
}

/* The streams of a frame, one for each section but the empty one. The first one holds the small planes. */
typedef struct frame_streams {
    make_stream **items;
    uint32_t count;
    uint32_t low;
    uint32_t groups;
} frame_streams;

static frame_streams split_frame(file_maker *f, const frame_plan *p, const canvas *c) {
    maker *m = &f->m;
    const uint32_t dim = 128U << p->group_shift;
    const uint32_t columns = divide_up(c->width, dim);
    const uint32_t low_columns = divide_up(c->width, dim * BLOCK);
    frame_streams s = {.low = low_columns * divide_up(c->height, dim * BLOCK),
                       .groups = columns * divide_up(c->height, dim)};
    s.items = make_alloc(m, (size_t)1U + s.low + (size_t)s.groups * p->passes, sizeof(make_stream *));
    make_stream *shared = make_alloc(m, 1U, sizeof *shared);
    shared->planes.count = plane_count(f);
    for (uint32_t i = 0; i < plane_count(f); ++i) {
        shared->planes.items[i] = make_plane_cut(m, &c->planes[i], 0U, 0U, c->width, c->height);
    }
    const bool shares_colours = p->is_drawing && make_chance(m, 2U); /* groups then list places in that palette */
    if (shares_colours && make_palette(m, shared)) {
        shared->is_empty = false;
    } else if (p->is_photo || p->is_drawing) {
        make_photo_front(m, shared, make_chance(m, 3U));
    } else if (f->is_page && c->width == f->width && make_palette(m, shared)) {
        shared->is_empty = false;
    } else {
        make_transforms(m, shared, make_pick(m, 4U));
    }
    s.items[s.count++] = shared;
    const make_planes all = shared->planes;
    uint32_t here = all.meta;
    while (here < all.count && all.items[here].width <= dim && all.items[here].height <= dim) {
        here += 1U;
    }
    shared->planes.count = here;
    shared->is_empty = true;
    for (uint32_t i = 0; i < here; ++i) {
        shared->is_empty = shared->is_empty && (all.items[i].width == 0U || all.items[i].height == 0U);
    }
    for (uint32_t i = 0; i < s.low; ++i) {
        const group_part g = {i % low_columns * dim * BLOCK, i / low_columns * dim * BLOCK, dim * BLOCK, LOW_SHIFT, 99};
        s.items[s.count++] = cut_stream(m, &all, here, g, 1U + s.low + i);
    }
    for (uint32_t i = 0; i < s.groups * p->passes; ++i) {
        const uint32_t pass = i / s.groups;
        const uint32_t group = i % s.groups;
        const group_part g = {group % columns * dim, group / columns * dim, dim, p->least_shift[pass],
                              ((pass == 0U) ? LOW_SHIFT : p->least_shift[pass - 1U]) - 1};
        s.items[s.count++] = cut_stream(m, &all, here, g, 1U + 3U * s.low + QUANT_STREAMS + i);
    }
    return s;
}

static void put_frame_data(file_maker *f, frame_plan *p, const canvas *c) {
    maker *m = &f->m;
    frame_streams s = split_frame(f, p, c);
    make_stream **sharing = make_alloc(m, s.count, sizeof(make_stream *));
    uint32_t shared = 0;
    const uint32_t way = (p->is_photo || p->is_drawing) ? 0U : make_pick(m, 3U); /* all, some or none share a tree */
    for (uint32_t i = 0; i < s.count; ++i) {
        make_stream *t = s.items[i];
        t->shares_tree = way == 0U || (way == 1U && make_chance(m, 2U));
        if (i > 0U && !t->is_empty && p->is_drawing && make_palette(m, t)) {
            t->is_empty = false;
        } else if (i > 0U && !t->is_empty && p->is_photo) {
            make_photo_front(m, t, true);
        } else if (i > 0U && !t->is_empty) {
            make_transforms(m, t, make_chance(m, 3U) ? 1U + make_pick(m, 2U) : 0U);
        }
        if (t->shares_tree && !t->is_empty) {
            sharing[shared++] = t;
        }
    }
    const bool is_single = s.groups == 1U && p->passes == 1U;
    const uint32_t sections = is_single ? 1U : s.count + 1U;
    tit_bits *w = make_alloc(m, sections, sizeof *w);
    if (p->has_patches) {
        make_append(m, &w[0], &p->patches);
        tit_drop(p->patches.data);
    }
    make_put(m, &w[0], 1U, 1U); /* what only lossy frames need */
    make_put(m, &w[0], (shared > 0U) ? 1U : 0U, 1U);
    make_codes codes;
    if (shared > 0U) {
        const bool numbers = p->is_drawing || make_chance(m, 2U);
        static const make_tree_style photos[3] = {MAKE_TREE_PHOTO, MAKE_TREE_LEVELS, MAKE_TREE_SLOPES};
        const make_tree_style photo = f->is_steepest  ? MAKE_TREE_STEEPEST
                                      : f->is_large   ? MAKE_TREE_LARGE
                                      : f->is_learned ? MAKE_TREE_LEARNED
                                                      : photos[make_pick(m, 3U)];
        const make_tree_style style = p->is_photo ? photo : numbers ? MAKE_TREE_NUMBERS : MAKE_TREE_ANY;
        make_put_tree(m, &w[0], sharing, shared, style, &codes);
    }
    for (uint32_t i = 0; i < s.count; ++i) {
        const uint32_t section = is_single ? 0U : (i <= s.low) ? i : i + 1U;
        if (i == 0U || !s.items[i]->is_empty) {
            make_put_planes(m, &w[section], s.items[i], &codes);
        }
        tit_drop(s.items[i]->front.data);
    }
    put_frame_header(f, p);
    put_sections(m, &f->out, w, sections);
}

/* The colours come from one slot, and so may each other plane from a slot of its own. */
static void show_frame(file_maker *f, const frame_plan *p, const canvas *c) {
    canvas onto = canvas_new(f, f->width, f->height);
    for (uint32_t i = 0; i < plane_count(f); ++i) {
        const tit_blend b = p->blends[(i < f->colours) ? 0U : i - f->colours + 1U];
        const canvas *from = &f->slots[b.source];
        for (uint32_t y = 0; from->is_there && !from->is_raw && y < f->height; ++y) {
            memcpy(onto.planes[i].data + (size_t)y * f->width, from->planes[i].data + (size_t)y * from->width,
                   f->width * sizeof(int32_t));
        }
    }
    put_on(f, c, 0U, 0U, c->width, c->height, &onto, p->left, p->top, p->blends);
    f->shown = onto;
}

/* A frame that is put on what is there: its size and place, how it is blended, and with what. */
static void pick_place(file_maker *f, frame_plan *p) {
    maker *m = &f->m;
    p->type = make_chance(m, 8U) ? TIT_FRAME_SKIPPED_PROGRESS : TIT_FRAME_REGULAR;
    p->has_crop = make_chance(m, 2U);
    if (p->has_crop) {
        p->width = 1U + make_pick(m, f->width + 20U);
        p->height = 1U + make_pick(m, f->height + 20U);
        p->left = (int32_t)make_pick(m, f->width + 10U) - (int32_t)make_pick(m, 30U);
        p->top = (int32_t)make_pick(m, f->height + 10U) - (int32_t)make_pick(m, 30U);
        p->covers = p->left <= 0 && p->top <= 0 && p->left + (int32_t)p->width >= (int32_t)f->width &&
                    p->top + (int32_t)p->height >= (int32_t)f->height;
    }
    uint32_t sources[TIT_SLOTS];
    uint32_t usable = 0;
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        if (!f->slots[i].is_raw) {
            sources[usable++] = i;
        }
    }
    const bool simple = make_chance(m, 2U);
    for (uint32_t i = 0; i <= f->extras; ++i) {
        p->blends[i] = (simple && i > 0U) ? p->blends[0] : pick_blend(f, 5U);
        if (f->extras == 0U && (p->blends[i].mode == TIT_BLEND_OVER || p->blends[i].mode == TIT_BLEND_ADD_OVER)) {
            p->blends[i].clamps = false;
        }
        if (usable == 0U) {
            p->blends[i] = (tit_blend){0};
            p->has_crop = false;
            p->covers = true;
            p->left = 0;
            p->top = 0;
            p->width = f->width;
            p->height = f->height;
        } else if (p->blends[i].mode != TIT_BLEND_REPLACE || !p->covers) {
            p->blends[i].source = (uint8_t)sources[make_pick(m, usable)];
        }
    }
    /* A plane that is replaced everywhere names no slot, and the first one is taken for it. */
    bool names_first = false;
    for (uint32_t i = 0; i <= f->extras; ++i) {
        names_first = names_first || (p->covers && p->blends[i].mode == TIT_BLEND_REPLACE);
    }
    for (uint32_t i = 0; i <= f->extras && names_first && f->slots[0].is_raw; ++i) {
        p->blends[i] = (tit_blend){0};
    }
    p->keeps_itself = !p->is_last && p->covers && p->blends[0].mode == TIT_BLEND_REPLACE && make_chance(m, 3U);
}

static void pick_sheet(file_maker *f, frame_plan *p) {
    maker *m = &f->m;
    p->type = TIT_FRAME_REFERENCE;
    p->keeps_itself = !make_chance(m, 6U);
    p->has_crop = !make_chance(m, 6U);
    if (p->has_crop) {
        const uint32_t most = (f->is_page && make_chance(m, 3U)) ? 400U : 90U;
        const uint32_t width = 1U + make_pick(m, most);
        const uint32_t height = 1U + make_pick(m, 90U);
        p->width = p->keeps_itself ? width : f->width;
        p->height = p->keeps_itself ? height : f->height;
    }
}

static void make_frame(file_maker *f, bool is_last) {
    maker *m = &f->m;
    frame_plan p = {.width = f->width, .height = f->height, .covers = true, .is_last = is_last, .passes = 1U};
    p.slot = make_pick(m, TIT_SLOTS);
    p.group_shift = (f->is_page || f->is_photo || f->is_drawing || make_chance(m, 2U)) ? 0U : make_pick(m, 4U);
    const bool is_sheet = !is_last && (f->is_page || make_chance(m, 2U));
    if (f->is_page && !is_sheet) {
        p.type = TIT_FRAME_REGULAR;
    } else if (is_sheet) {
        pick_sheet(f, &p);
    } else {
        if (!f->is_simple) {
            pick_place(f, &p);
        }
        if ((!f->is_photo && !f->is_drawing) || make_chance(m, 6U)) {
            pick_passes(m, &p);
        }
    }
    p.is_photo = plane_count(f) <= 4U && p.passes == 1U && make_chance(m, f->is_photo ? 1U : 6U);
    p.is_drawing = !p.is_photo && plane_count(f) <= 4U && p.passes == 1U &&
                   make_chance(m, f->is_drawing ? 1U
                                  : is_sheet    ? 2U
                                                : 6U);
    canvas c = draw_canvas(f, p.width, p.height, f->is_page ? is_sheet : make_chance(m, 4U));
    for (uint32_t i = 0; i < plane_count(f) && (f->is_page || p.is_drawing) && !f->is_wild; ++i) {
        calm_plane(&c.planes[i], is_sheet || p.is_drawing);
    }
    for (uint32_t i = 0; i < f->colours && p.is_photo && !f->is_page && make_chance(m, 2U); ++i) {
        stretch_plane(&c.planes[i], 1 + (int32_t)make_pick(m, 3U));
    }
    if (p.is_photo && !f->is_page && make_chance(m, 6U)) {
        shake_planes(f, &c);
    }
    const bool is_flat = f->is_large && make_chance(m, 2U); /* a short file, for which a reader does less work */
    canvas drawn = canvas_new(f, p.width, p.height);
    for (uint32_t i = 0; i < plane_count(f); ++i) {
        if (is_flat) {
            memset(c.planes[i].data, 0, (size_t)p.width * p.height * sizeof(int32_t));
        }
        memcpy(drawn.planes[i].data, c.planes[i].data, (size_t)p.width * p.height * sizeof(int32_t));
    }
    make_patches(f, &p, &drawn);
    put_frame_data(f, &p, &c);
    if (!is_sheet) {
        show_frame(f, &p, &drawn);
    }
    if (!is_last) {
        f->slots[p.slot] = (is_sheet || p.keeps_itself) ? drawn : f->shown;
        f->slots[p.slot].is_raw = p.keeps_itself;
    }
}

/* A small picture of the picture, which the reader has to step over. */
static void make_preview(file_maker *f) {
    frame_plan p = {.width = f->preview_width, .height = f->preview_height, .covers = true, .passes = 1U};
    p.is_last = true;
    const canvas c = draw_canvas(f, p.width, p.height, false);
    put_frame_data(f, &p, &c);
}

static void put_size(file_maker *f, uint32_t width, uint32_t height) {
    static const tit_u32 field = {.offset = {1U, 1U, 1U, 1U}, .bits = {9U, 13U, 18U, 30U}};
    maker *m = &f->m;
    tit_bits *w = &f->out;
    const bool in_blocks = width % BLOCK == 0U && height % BLOCK == 0U && width <= 256U && height <= 256U;
    const bool is_square = width == height && make_chance(m, 2U);
    make_put(m, w, in_blocks ? 1U : 0U, 1U);
    if (in_blocks) {
        make_put(m, w, height / BLOCK - 1U, 5U);
    } else {
        make_put_u32(m, w, &field, height);
    }
    make_put(m, w, is_square ? 1U : 0U, 3U);
    if (!is_square && in_blocks) {
        make_put(m, w, width / BLOCK - 1U, 5U);
    } else if (!is_square) {
        make_put_u32(m, w, &field, width);
    }
}

static void put_depth(maker *m, tit_bits *w, uint32_t depth) {
    static const tit_u32 field = {.offset = {8U, 10U, 12U, 1U}, .bits = {0U, 0U, 0U, 6U}};
    make_put(m, w, 0U, 1U);
    make_put_u32(m, w, &field, depth);
}

static void put_extra(file_maker *f, uint32_t i) {
    static const tit_u32 enum_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 6U}};
    static const tit_u32 shift_field = {.offset = {0U, 3U, 4U, 1U}, .bits = {0U, 0U, 0U, 3U}};
    maker *m = &f->m;
    tit_bits *w = &f->out;
    if (f->types[i] == 0U && f->depths[i] == 8U && !f->is_multiplied && make_chance(m, 2U)) {
        make_put(m, w, 1U, 1U);
        return;
    }
    make_put(m, w, 0U, 1U);
    make_put_u32(m, w, &enum_field, f->types[i]);
    put_depth(m, w, f->depths[i]);
    make_put_u32(m, w, &shift_field, 0U);
    put_name(m, w);
    if (f->types[i] == 0U) {
        make_put(m, w, f->is_multiplied ? 1U : 0U, 1U);
    }
}

/* A list of bytes in the contexts of a colour profile, whose first two numbers readers look at. */
static void put_profile(maker *m, tit_bits *w) {
    static const char groups[2][8] = {"azAZ", "09.,"};
    make_numbers list = {0};
    const uint32_t size = 2U + make_pick(m, 270U);
    uint32_t last = 0;
    uint32_t second_last = 0;
    make_put_u64(m, w, size);
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t kinds[2];
        for (uint32_t k = 0; k < 2U; ++k) {
            const uint32_t v = (k == 0U) ? last : second_last;
            const bool is_letter = (v >= 'a' && v <= 'z') || (v >= 'A' && v <= 'Z');
            const bool is_digit = (v >= '0' && v <= '9') || v == '.' || v == ',';
            const uint32_t others[2] = {(v < 2U)     ? 2U + v
                                        : (v < 16U)  ? 4U
                                        : (v < 241U) ? 7U
                                        : (v < 255U) ? 5U
                                                     : 6U,
                                        (v < 16U)    ? 2U
                                        : (v < 241U) ? 4U
                                                     : 3U};
            kinds[k] = is_letter ? 0U : is_digit ? 1U : others[k];
        }
        second_last = last;
        const char *group = groups[make_pick(m, 2U)];
        last = make_chance(m, 2U) ? (uint8_t)group[make_pick(m, 4U)] : (make_pick(m, 36U) + 238U) % 256U;
        if (i < 2U) { /* how long the profile is, and how much of what follows are commands */
            last = make_pick(m, (i == 0U || size > 129U) ? 128U : size - 1U);
        }
        make_add(m, &list, (i > 128U) ? 1U + kinds[0] + 8U * kinds[1] : 0U, last);
    }
    make_put_numbers(m, w, &list, 41U);
}

static void put_picture_header(file_maker *f) {
    static const tit_u32 enum_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 6U}};
    static const tit_u32 extras_field = {.offset = {0U, 1U, 2U, 1U}, .bits = {0U, 0U, 4U, 12U}};
    static const tit_u32 preview_field = {.offset = {1U, 65U, 321U, 1345U}, .bits = {6U, 8U, 10U, 12U}};
    maker *m = &f->m;
    tit_bits *w = &f->out;
    make_put(m, w, 0x0AFFU, 16U);
    put_size(f, f->width, f->height);
    make_put(m, w, 0U, 1U);
    const bool has_more = f->orientation != 1U || f->preview_width > 0U || make_chance(m, 4U);
    make_put(m, w, has_more ? 1U : 0U, 1U);
    if (has_more) {
        const bool has_shown_size = make_chance(m, 4U);
        make_put(m, w, f->orientation - 1U, 3U);
        make_put(m, w, has_shown_size ? 1U : 0U, 1U);
        if (has_shown_size) {
            put_size(f, 1U + make_pick(m, 500U), 1U + make_pick(m, 500U));
        }
        make_put(m, w, (f->preview_width > 0U) ? 1U : 0U, 1U);
        if (f->preview_width > 0U) {
            make_put(m, w, 0U, 1U);
            make_put_u32(m, w, &preview_field, f->preview_height);
            make_put(m, w, 0U, 3U);
            make_put_u32(m, w, &preview_field, f->preview_width);
        }
        make_put(m, w, 0U, 1U); /* no animation */
    }
    put_depth(m, w, f->depth);
    make_put(m, w, 1U, 1U);
    make_put_u32(m, w, &extras_field, f->extras);
    for (uint32_t i = 0; i < f->extras; ++i) {
        put_extra(f, i);
    }
    make_put(m, w, 0U, 1U); /* not XYB */
    if (f->has_profile) {
        make_put(m, w, 1U << 1U, 2U);
        make_put_u32(m, w, &enum_field, (f->colours == 3U) ? 0U : 1U);
    } else if (f->colours == 3U && make_chance(m, 2U)) {
        make_put(m, w, 1U, 1U);
    } else {
        make_put(m, w, 0U, 2U);
        make_put_u32(m, w, &enum_field, (f->colours == 3U) ? 0U : 1U);
        make_put_u32(m, w, &enum_field, 1U);
        if (f->colours == 3U) {
            make_put_u32(m, w, &enum_field, 1U);
        }
        make_put(m, w, 0U, 1U);
        make_put_u32(m, w, &enum_field, 13U);
        make_put_u32(m, w, &enum_field, make_pick(m, 4U));
    }
    if (has_more) {
        make_put(m, w, 1U, 1U);
    }
    put_extensions(m, w);
    make_put(m, w, 1U, 1U);
    if (f->has_profile) {
        put_profile(m, w);
    }
    CHECK(tit_bits_reserve(w, TIT_BITS_SLACK));
    tit_align(w);
}

static void pick_page(file_maker *f) {
    maker *m = &f->m;
    f->is_page = true;
    f->is_wild = make_chance(m, 4U);
    f->width = 129U + make_pick(m, 200U);
    f->height = 1U + make_pick(m, 250U);
    f->depth = 8U;
    f->extras = make_pick(m, 2U);
    f->colours = make_chance(m, 6U) ? 1U : 3U;
    f->types[0] = 0U;
    f->depths[0] = 8U;
    f->alpha = (f->extras > 0U) ? 0 : TIT_NO_ALPHA;
    f->orientation = 1U;
}

static void pick_picture(file_maker *f) {
    static const uint8_t depths[8] = {8, 8, 8, 8, 8, 1, 2, 4};
    static const uint8_t types[6] = {0, 0, 0, 1, 3, 6};
    maker *m = &f->m;
    const uint32_t most = make_chance(m, 6U) ? 330U : 90U;
    f->width = 1U + make_pick(m, most);
    f->height = 1U + make_pick(m, most);
    if (make_chance(m, 25U)) { /* more than one group of the lowest frequencies */
        f->width = 1000U + make_pick(m, 300U);
        f->height = 1U + make_pick(m, 20U);
    }
    f->colours = make_chance(m, 4U) ? 1U : 3U;
    f->depth = depths[make_pick(m, sizeof depths)];
    f->extras = make_chance(m, 2U) ? 0U : 1U + make_pick(m, MOST_EXTRAS);
    f->alpha = TIT_NO_ALPHA;
    for (uint32_t i = 0; i < f->extras; ++i) {
        f->types[i] = types[make_pick(m, sizeof types)];
        f->depths[i] = make_chance(m, 2U) ? f->depth : depths[make_pick(m, sizeof depths)];
        f->alpha = (f->types[i] == 0U && f->alpha == TIT_NO_ALPHA) ? (int32_t)i : f->alpha;
    }
    f->orientation = make_chance(m, 2U) ? 1U : 1U + make_pick(m, 8U);
    if (make_chance(m, 4U)) {
        pick_page(f);
    } else if (make_chance(m, 8U)) {
        f->is_photo = make_chance(m, 2U);
        f->is_drawing = !f->is_photo;
        f->width = 100U + make_pick(m, 500U);
        f->height = 100U + make_pick(m, 400U);
        f->extras = (f->extras > 1U) ? 1U : f->extras;
        f->alpha = (f->extras > 0U && f->types[0] == 0U) ? 0 : TIT_NO_ALPHA;
        f->is_simple = make_chance(m, 2U);
        if (f->is_simple) {
            f->orientation = 1U;
            f->depth = f->depths[0] = 8U;
        }
    }
    f->has_profile = make_chance(m, 16U);
    if (make_chance(m, 10U)) {
        f->preview_width = 1U + make_pick(m, 80U);
        f->preview_height = 1U + make_pick(m, 80U);
    }
}

static void pick_photo(file_maker *f) {
    maker *m = &f->m;
    f->is_photo = f->is_simple = true;
    f->width = 200U + make_pick(m, 400U);
    f->height = 200U + make_pick(m, 200U);
    f->colours = make_chance(m, 6U) ? 1U : 3U;
    f->extras = make_chance(m, 3U) ? 1U : 0U; /* of type 0, which is alpha */
    f->alpha = (f->extras > 0U) ? 0 : TIT_NO_ALPHA;
    f->depth = f->depths[0] = 8U;
    f->orientation = 1U;
}

static void pick_learned(file_maker *f) {
    pick_photo(f);
    f->is_learned = true;
    if (make_chance(&f->m, 2U)) { /* a few low groups, which make a file that a fuzzer can work with */
        f->width = 129U + make_pick(&f->m, 500U);
        f->height = 4U + make_pick(&f->m, 20U);
    }
}

/* Groups are low, so that there are fewer samples in each than nodes in the tree. */
static void pick_large(file_maker *f) {
    pick_photo(f);
    f->is_learned = f->is_large = true;
    f->colours = 3U; /* as readers allow so many nodes only to so many samples */
    f->width = 4000U;
    f->height = 16U + make_pick(&f->m, 30U);
}

static void pick_steepest(file_maker *f) {
    pick_photo(f);
    f->is_steepest = true;
    f->colours = 1U;
}

static uint8_t to_byte(int32_t v, int32_t full) {
    return (uint8_t)(((v < 0) ? 0 : (v > full) ? full : v) * 255 / full);
}

/* Turns the shown samples as the orientation says. */
static void show_picture(file_maker *f, made_file *file) {
    const bool swaps = f->orientation > 4U;
    file->width = swaps ? f->height : f->width;
    file->height = swaps ? f->width : f->height;
    file->has_alpha = f->alpha != TIT_NO_ALPHA;
    file->is_multiplied = file->has_alpha && f->is_multiplied;
    file->is_exact = f->is_exact;
    file->rgba = malloc((size_t)f->width * f->height * 4U);
    CHECK(file->rgba != NULL);
    for (uint32_t y = 0; y < f->height; ++y) {
        for (uint32_t x = 0; x < f->width; ++x) {
            const uint32_t back_x = f->width - 1U - x;
            const uint32_t back_y = f->height - 1U - y;
            const uint32_t places[8][2] = {{x, y}, {back_x, y}, {back_x, back_y}, {x, back_y},
                                           {y, x}, {back_y, x}, {back_y, back_x}, {y, back_x}};
            const uint32_t *to = places[f->orientation - 1U];
            uint8_t *rgba = file->rgba + ((size_t)to[1] * file->width + to[0]) * 4U;
            const size_t at = (size_t)y * f->width + x;
            for (uint32_t i = 0; i < 3U; ++i) {
                rgba[i] = to_byte(f->shown.planes[(f->colours == 3U) ? i : 0U].data[at], full_of(f, 0U));
            }
            const uint32_t alpha = file->has_alpha ? f->colours + (uint32_t)f->alpha : 0U;
            rgba[3] = file->has_alpha ? to_byte(f->shown.planes[alpha].data[at], full_of(f, alpha)) : 255U;
        }
    }
}

static void put_box(maker *m, tit_bits *w, const char *type, const uint8_t *index, const uint8_t *data, size_t size,
                    bool may_be_open) {
    const size_t content = size + ((index != NULL) ? 4U : 0U);
    const bool is_open = may_be_open && make_chance(m, 3U);
    const bool is_long = !is_open && make_chance(m, 6U);
    const size_t whole = is_open ? 0U : is_long ? 1U : content + 8U;
    CHECK(tit_bits_reserve(w, content + 2U * TIT_BITS_SLACK));
    tit_put(w, __builtin_bswap32((uint32_t)whole), 32U);
    for (uint32_t i = 0; i < 4U; ++i) {
        tit_put(w, (uint8_t)type[i], 8U);
    }
    if (is_long) {
        tit_put(w, 0U, 32U);
        tit_put(w, __builtin_bswap32((uint32_t)(content + 16U)), 32U);
    }
    for (uint32_t i = 0; index != NULL && i < 4U; ++i) {
        tit_put(w, index[i], 8U);
    }
    for (size_t i = 0; i < size; ++i) {
        tit_put(w, data[i], 8U);
    }
}

static void put_other_box(maker *m, tit_bits *w) {
    static const uint8_t text[] = "<x>a box that has nothing to do with pixels</x>";
    if (make_chance(m, 3U)) {
        put_box(m, w, make_chance(m, 2U) ? "xml " : "abcd", NULL, text, sizeof text - 1U, false);
    }
}

/* Puts the codestream into a container, in one piece or in several. */
static void put_container(maker *m, const tit_bits *stream, tit_bits *w) {
    static const uint8_t front[] = {0,   0,   0,   12,  'J', 'X', 'L', ' ', 13, 10, 0x87, 10, 0,   0,   0,   20,
                                    'f', 't', 'y', 'p', 'j', 'x', 'l', ' ', 0,  0,  0,    0,  'j', 'x', 'l', ' '};
    CHECK(tit_bits_reserve(w, sizeof front + TIT_BITS_SLACK));
    for (size_t i = 0; i < sizeof front; ++i) {
        tit_put(w, front[i], 8U);
    }
    put_other_box(m, w);
    if (make_chance(m, 2U)) {
        const bool ends = make_chance(m, 2U);
        put_box(m, w, "jxlc", NULL, stream->data, stream->len, ends);
        if (!ends) {
            put_other_box(m, w);
        }
        return;
    }
    size_t at = 0;
    for (uint32_t i = 0; at < stream->len; ++i) {
        const size_t left = stream->len - at;
        const size_t size = make_chance(m, 4U) ? left : make_pick(m, (uint32_t)left + 1U);
        const bool is_last = size == left;
        const uint8_t index[4] = {is_last ? 0x80U : 0U, 0U, (uint8_t)(i >> 8U), (uint8_t)i};
        put_box(m, w, "jxlp", index, stream->data + at, size, is_last);
        at += size;
        if (!is_last) {
            put_other_box(m, w);
        }
    }
}

static void open_file(uint64_t seed, uint32_t rough, void (*pick)(file_maker *f), made_file *file) {
    file_maker *f = calloc(1U, sizeof *f);
    CHECK(f != NULL);
    maker *m = &f->m;
    maker_open(m, seed, 0U);
    f->is_exact = true;
    pick(f);
    f->is_multiplied = (m->state >> 33U) % 4U == 0U; /* no new random number, which would make other files */
    m->rough = rough;
    put_picture_header(f);
    if (f->preview_width > 0U) {
        make_preview(f);
    }
    const uint32_t frames = (f->is_simple || make_chance(m, 2U)) ? 1U : 1U + make_pick(m, MOST_FRAMES);
    for (uint32_t i = 0; i < frames; ++i) {
        make_frame(f, i + 1U == frames);
    }
    *file = (made_file){.has_profile = f->has_profile};
    show_picture(f, file);
    tit_bits boxed = {0};
    if (make_chance(m, 2U)) {
        put_container(m, &f->out, &boxed);
    }
    const tit_bits *from = (boxed.data != NULL) ? &boxed : &f->out;
    file->size = from->len;
    file->data = malloc(from->len);
    CHECK(file->data != NULL);
    memcpy(file->data, from->data, from->len);
    if (rough != 0U) {
        free(file->rgba);
        file->rgba = NULL;
    }
    tit_drop(boxed.data);
    tit_drop(f->out.data);
    maker_close(m);
    free(f);
}

void made_file_open(uint64_t seed, uint32_t rough, made_file *file) {
    open_file(seed, rough, pick_picture, file);
}

void made_photo_open(uint64_t seed, made_file *file) {
    open_file(seed, 0U, pick_photo, file);
}

void made_learned_open(uint64_t seed, made_file *file) {
    open_file(seed, 0U, pick_learned, file);
}

void made_large_open(uint64_t seed, made_file *file) {
    open_file(seed, 0U, pick_large, file);
}

void made_steepest_open(uint64_t seed, made_file *file) {
    open_file(seed, 0U, pick_steepest, file);
}

void made_file_close(made_file *file) {
    free(file->data);
    free(file->rgba);
    *file = (made_file){0};
}
