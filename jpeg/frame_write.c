#include "frame_write.h"

#include <stdatomic.h>

#include "ac_write.h"
#include "dc_write.h"
#include "memory.h"
#include "profile_write.h"

enum {
    GROUP_SIDE = 256,
    FRONT_BYTES = 256,
    NO_SMOOTHING = 128 - 17, /* the flag that keeps readers from smoothing the lowest frequencies, less an offset */
    USUAL_FACTOR = 0, /* choice for the units of factors between channels */
    NO_FACTOR = 128, /* for the lowest frequencies */
};

static const tit_u32 size_field = {.offset = {1U, 1U, 1U, 1U}, .bits = {9U, 13U, 18U, 30U}};
static const tit_u32 choice_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 6U}};
static const tit_u32 section_field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};

typedef struct writer {
    tit_pool *pool;
    tij_jpeg *jpeg;
    const tij_about *about;
    bool is_rgb;
    tij_channels channels;
    tij_component *components[TIJ_CHANNELS]; /* those of the channels */
    tij_factors factors;
    tij_dc dc;
    tij_ac ac;
    tit_code_scratch scratch;
    uint32_t low_groups;
    uint32_t groups;
    tit_bits *sections; /* the first one, those of low groups, the shared one of coefficients, and those of groups */
    _Atomic bool failed;
} writer;

static bool put_picture_header(writer *w, tit_bits *out) {
    enum { SPACE_GREY = 1, WHITE_D65 = 1, CURVE_SRGB = 13, INTENT_RELATIVE = 1 };
    const bool is_grey = w->jpeg->component_count == 1U;
    const bool is_turned = w->about->orientation > 1U;
    const bool has_profile = w->about->profile.size > 0U;
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    tit_put(out, 0x0AFFU, 16U);
    tit_put(out, 0U, 1U);
    tit_put_u32(out, &size_field, w->jpeg->height);
    tit_put(out, 0U, 3U); /* the width is written out */
    tit_put_u32(out, &size_field, w->jpeg->width);
    tit_put(out, 0U, 1U); /* not all defaults */
    tit_put(out, is_turned ? 1U : 0U, 1U);
    if (is_turned) {
        tit_put(out, w->about->orientation - 1U, 3U);
        tit_put(out, 0U, 3U); /* no size of its own, preview or animation */
    }
    tit_put(out, 0U, 3U); /* 8-bit integers */
    tit_put(out, 1U, 1U); /* buffers of 16 bits suffice */
    tit_put(out, 0U, 2U); /* no other channels */
    tit_put(out, 0U, 1U); /* not XYB */
    if (!is_grey && !has_profile) {
        tit_put(out, 1U, 1U); /* sRGB */
    } else {
        tit_put(out, 0U, 1U);
        tit_put(out, has_profile ? 1U : 0U, 1U);
        tit_put_u32(out, &choice_field, is_grey ? SPACE_GREY : 0U);
        if (!has_profile) {
            tit_put_u32(out, &choice_field, WHITE_D65);
            tit_put(out, 0U, 1U); /* no gamma */
            tit_put_u32(out, &choice_field, CURVE_SRGB);
            tit_put_u32(out, &choice_field, INTENT_RELATIVE);
        }
    }
    if (is_turned) {
        tit_put(out, 1U, 1U); /* the usual brightness */
    }
    tit_put(out, 0U, 2U); /* no extensions */
    tit_put(out, 1U, 1U); /* default transform data */
    if (has_profile && !tij_profile_write(w->about->profile.data, w->about->profile.size, out, w->pool, &w->scratch)) {
        return false;
    }
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    tit_align(out);
    return true;
}

/* The number that the format has for sampling factors of 1 or 2. */
static uint32_t factors_code(const tij_component *c) {
    return (c->across == 2U) ? ((c->down == 2U) ? 1U : 2U) : ((c->down == 2U) ? 3U : 0U);
}

static bool put_frame_header(const writer *w, tit_bits *out) {
    const uint32_t count = (w->groups == 1U) ? 1U : 2U + w->low_groups + w->groups;
    if (!tit_bits_reserve(out, FRONT_BYTES + (size_t)count * 4U)) {
        return false;
    }
    tit_put(out, 0U, 4U); /* not all defaults; a usual frame of blocks */
    tit_put(out, 2U | NO_SMOOTHING << 2U, 10U);
    tit_put(out, w->is_rgb ? 0U : 1U, 1U);
    for (uint32_t c = 0; !w->is_rgb && c < TIJ_CHANNELS; ++c) {
        const uint32_t i = tij_component_of(c, w->jpeg->component_count, false);
        tit_put(out, factors_code(&w->jpeg->components[i]), 2U);
    }
    tit_put(out, 0U, 2U); /* not enlarged */
    tit_put(out, 0U, 3U); /* one pass, no crop */
    tit_put(out, 0U, 2U); /* replaces what is below */
    tit_put(out, 1U, 1U); /* the last frame */
    tit_put(out, 0U, 2U); /* no name */
    tit_put(out, 0U, 4U); /* no filters */
    tit_put(out, 0U, 4U); /* no extensions */
    tit_put(out, 0U, 1U); /* sections in their natural order */
    tit_align(out);
    for (uint32_t i = 0; i < count; ++i) {
        tit_put_u32(out, &section_field, (uint32_t)w->sections[i].len);
    }
    tit_align(out);
    return true;
}

/* A number with a fraction in 16 bits, for numbers from 1 / 16384 up. */
static uint32_t half_from(float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof bits);
    bits += 1U << 12U; /* rounds */
    return ((bits >> 23U) - 112U) << 10U | (bits >> 13U & 1023U);
}

/* What all groups share, up to the groups of the lowest frequencies. */
static bool put_first_section(writer *w, tit_bits *out) {
    if (!tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* steps of its own for the lowest frequencies, in 128ths */
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        tit_put(out, half_from((float)w->channels.quants[c][0] * 128.0F / 2040.0F), 16U);
    }
    tit_put_u32(out, &tij_scale_field, TIJ_SCALE_ONE);
    tit_put_u32(out, &tij_low_scale_field, 1U);
    if (!tij_ac_put_contexts(&w->ac, out, w->pool, &w->scratch) || !tit_bits_reserve(out, FRONT_BYTES)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* not the usual factors between channels, which are not 0 */
    tit_put(out, USUAL_FACTOR, 2U);
    tit_put(out, 0U, 32U);
    tit_put(out, NO_FACTOR | NO_FACTOR << 8U, 16U);
    return tij_dc_put_codes(&w->dc, out, w->pool, &w->scratch);
}

static bool put_shared_coefficients(writer *w, tit_bits *out) {
    if (!tij_dc_put_quants(&w->dc, out) || !tit_bits_reserve(out, 16U)) {
        return false;
    }
    tit_put(out, 0U, tij_ceil_log2(w->groups)); /* one set of codes for all groups */
    return tij_ac_put_codes(&w->ac, out, w->pool, &w->scratch);
}

static void put_low_group(void *context, uint32_t worker, uint32_t index) {
    writer *w = context;
    (void)worker;
    if (!tij_dc_put_group(&w->dc, index, &w->sections[1U + index])) {
        atomic_store(&w->failed, true);
    }
}

static void put_groups(void *context, uint32_t worker, uint32_t index) {
    writer *w = context;
    (void)worker;
    uint32_t numbers[TIT_STREAMS_AT_ONCE];
    tit_bits *out[TIT_STREAMS_AT_ONCE];
    uint32_t count = 0;
    for (uint32_t g = index * TIT_STREAMS_AT_ONCE; g < w->groups && count < TIT_STREAMS_AT_ONCE; ++g) {
        numbers[count] = g;
        out[count++] = &w->sections[2U + w->low_groups + g];
    }
    if (!tij_ac_put_groups(&w->ac, numbers, out, count)) {
        atomic_store(&w->failed, true);
    }
}

static bool put_sections(writer *w) {
    const uint32_t count = 2U + w->low_groups + w->groups;
    w->sections = tit_new_zeroed(count, sizeof *w->sections);
    if (w->sections == NULL || !tij_factors_choose(w->pool, &w->channels, w->components, &w->factors) ||
        !tij_dc_open(&w->dc, w->pool, &w->channels, &w->factors) || !tij_ac_open(&w->ac, w->pool, &w->channels) ||
        !put_first_section(w, &w->sections[0]) || !put_shared_coefficients(w, &w->sections[1U + w->low_groups])) {
        return false;
    }
    tit_pool_run(w->pool, w->low_groups, put_low_group, w);
    tit_pool_run(w->pool, (w->groups + TIT_STREAMS_AT_ONCE - 1U) / TIT_STREAMS_AT_ONCE, put_groups, w);
    if (atomic_load(&w->failed)) {
        return false;
    }
    if (w->groups == 1U) { /* all of it follows each other in one section */
        for (uint32_t i = 1; i < count; ++i) {
            if (!tit_put_bits(&w->sections[0], &w->sections[i])) {
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!tit_bits_reserve(&w->sections[i], 0U)) {
            return false;
        }
        tit_align(&w->sections[i]);
    }
    return true;
}

static bool open_channels(writer *w) {
    tij_jpeg *j = w->jpeg;
    const uint32_t across = tij_most_across(j);
    const uint32_t down = tij_most_down(j);
    w->is_rgb = tij_jpeg_is_rgb(j);
    if (w->is_rgb && (across > 1U || down > 1U)) {
        return false;
    }
    tij_channels *ch = &w->channels;
    ch->columns = tij_divide_up(j->width, 8U * across) * across;
    ch->rows = tij_divide_up(j->height, 8U * down) * down;
    for (uint32_t c = 0; c < TIJ_CHANNELS; ++c) {
        tij_component *p = &j->components[tij_component_of(c, j->component_count, w->is_rgb)];
        ch->quants[c] = j->quants[p->quant].values;
        w->components[c] = (j->component_count == 1U && c != 1U) ? NULL : p;
        ch->components[c] = w->components[c];
        ch->shifts.x[c] = (uint8_t)(across / p->across - 1U);
        ch->shifts.y[c] = (uint8_t)(down / p->down - 1U);
        ch->dc_offsets[c] = w->is_rgb ? 1024 / (int32_t)ch->quants[c][0] : 0;
    }
    return true;
}

titellus_status tij_frame_write(tit_pool *pool, tij_jpeg *jpeg, const tij_about *about, tit_file *file) {
    writer *w = tit_new_zeroed(1U, sizeof *w);
    if (w == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    w->pool = pool;
    w->jpeg = jpeg;
    w->about = about;
    atomic_init(&w->failed, false);
    if (!open_channels(w)) {
        return TITELLUS_UNSUPPORTED;
    }
    w->low_groups = tij_low_group_count(&w->channels);
    w->groups = tij_divide_up(jpeg->width, GROUP_SIDE) * tij_divide_up(jpeg->height, GROUP_SIDE);
    if (2U + w->low_groups + w->groups > TIT_MAX_SECTIONS) {
        return TITELLUS_TOO_LARGE;
    }
    tit_bits front = {0};
    bool ok =
        put_picture_header(w, &front) && put_sections(w) && put_frame_header(w, &front) && tit_add_bits(file, &front);
    const uint32_t count = (w->groups == 1U) ? 1U : 2U + w->low_groups + w->groups;
    for (uint32_t i = 0; ok && i < count; ++i) {
        ok = tit_add_bits(file, &w->sections[i]);
    }
    return ok ? TITELLUS_OK : TITELLUS_NO_MEMORY;
}
