#include "read_sheet.h"

enum {
    PLACES = 4,
};

/* The mixed pixels of a palette, and a last one for numbers outside of it. False when a colour needs more bits. */
static bool fill_tints(tit_read_frame *sheet) {
    const tit_plane *palette = &sheet->shared.planes[0];
    for (uint32_t i = 0; i < palette->width; ++i) {
        int16_t pixel[PLACES] = {0};
        for (uint32_t k = 0; k < PLACES; ++k) {
            const int32_t plane = sheet->mixed_planes[k];
            const int32_t v = (plane == TIT_NO_ALPHA) ? 0 : palette->data[(size_t)plane * palette->stride + i];
            if (v < INT16_MIN || v > INT16_MAX) {
                return false;
            }
            pixel[k] = (int16_t)v;
        }
        memcpy(&sheet->tints[i], pixel, sizeof pixel);
    }
    sheet->tints[palette->width] = 0U;
    return true;
}

titellus_status tit_sheet_reserve(const tit_frame_context *context, const int32_t *planes, tit_read_frame *sheet) {
    tit_guard *guard = context->guard;
    const tit_frame_header *f = &sheet->header;
    if (sheet->mixed != NULL && memcmp(sheet->mixed_planes, planes, sizeof sheet->mixed_planes) == 0) {
        return TITELLUS_OK;
    }
    if (sheet->mixed == NULL) {
        sheet->mixed = tit_guard_alloc(guard, (size_t)f->width * f->height, PLACES * sizeof *sheet->mixed);
        sheet->mixes = tit_guard_alloc(guard, tit_frame_groups(f), 1U);
        if (sheet->mixed == NULL || sheet->mixes == NULL) {
            return tit_guard_status(guard);
        }
    }
    memset(sheet->mixes, TIT_MIX_NONE, tit_frame_groups(f));
    memcpy(sheet->mixed_planes, planes, sizeof sheet->mixed_planes);
    tit_guard_free(guard, sheet->tints);
    sheet->tints = NULL;
    if (tit_frame_is_indexed(context, sheet)) {
        sheet->tints = tit_guard_alloc(guard, (size_t)sheet->shared.planes[0].width + 1U, sizeof *sheet->tints);
        if (sheet->tints == NULL) {
            return tit_guard_status(guard);
        }
        if (!fill_tints(sheet)) {
            tit_guard_free(guard, sheet->tints);
            sheet->tints = NULL;
        }
    }
    return TITELLUS_OK;
}

static int16_t *mixed_at(const tit_read_frame *sheet, uint32_t left, uint32_t top) {
    return sheet->mixed + ((size_t)top * sheet->header.width + left) * PLACES;
}

/* Where the rows of numbers of a group go. */
typedef struct tint_writer {
    const tit_read_frame *sheet;
    tit_area area;
    bool fits;
} tint_writer;

/* These give false when a number lies outside of the palette. */
static bool put_tints(const tint_writer *w, const int32_t *numbers, uint32_t width, int16_t *to) {
    const uint32_t count = w->sheet->shared.planes[0].width;
    uint32_t outside = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t n = (uint32_t)numbers[x];
        outside |= (n >= count) ? 1U : 0U;
        memcpy(to + (size_t)x * PLACES, &w->sheet->tints[(n < count) ? n : count], sizeof *w->sheet->tints);
    }
    return outside == 0U;
}

static void take_numbers(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to) {
    tint_writer *w = context;
    (void)from;
    (void)to;
    w->fits = put_tints(w, row, w->area.width, mixed_at(w->sheet, w->area.left, w->area.top + y)) && w->fits;
}

/* Mixes finished planes. False when a sample needs more than 16 bits. */
static bool mix_planes(const tit_read_frame *sheet, const tit_plane *planes, tit_area a) {
    uint32_t outside = 0;
    for (uint32_t y = 0; y < a.height; ++y) {
        int16_t *row = mixed_at(sheet, a.left, a.top + y);
        for (uint32_t k = 0; k < PLACES; ++k) {
            const int32_t plane = sheet->mixed_planes[k];
            int16_t *to = row + k;
            const int32_t *from =
                (plane == TIT_NO_ALPHA) ? NULL : planes[plane].data + (size_t)y * planes[plane].stride;
            for (uint32_t x = 0; x < a.width; ++x) {
                const int32_t sample = (from == NULL) ? 0 : from[x];
                const int16_t v = (int16_t)(uint16_t)((uint32_t)sample & UINT16_MAX);
                to[(size_t)x * PLACES] = v;
                outside |= (uint32_t)(sample ^ v);
            }
        }
    }
    return outside == 0U;
}

static titellus_status read_group(const tit_frame_context *context, tit_read_frame *sheet, uint32_t group) {
    const tit_area area = tit_area_of_group(&sheet->header, group);
    if (sheet->tints != NULL) {
        tint_writer w = {.sheet = sheet, .area = area, .fits = true};
        const tit_row_sink sink = {.take = take_numbers, .context = &w};
        const titellus_status status = tit_frame_read_indices(context, sheet, group, &sink);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (w.fits) {
            sheet->mixes[group] = TIT_MIX_DONE;
            return TITELLUS_OK;
        }
    }
    if (!sheet->local && !sheet->complete) {
        sheet->mixes[group] = TIT_MIX_IMPOSSIBLE; /* its planes have yet to be made */
        return TITELLUS_OK;
    }
    tit_modular samples;
    const titellus_status status = tit_frame_read_group(context, sheet, group, &samples);
    if (status == TITELLUS_OK) {
        sheet->mixes[group] = mix_planes(sheet, samples.planes, area) ? TIT_MIX_DONE : TIT_MIX_IMPOSSIBLE;
    }
    tit_modular_close(context->guard, &samples);
    return status;
}

titellus_status tit_sheet_read(const tit_frame_context *context, tit_read_frame *sheet, const uint32_t *groups,
                               uint32_t count) {
    tit_lane_batch b = {.count = count};
    tit_lane_target targets[TIT_MOST_LANES];
    titellus_status status = TITELLUS_OK;
    if (sheet->lanes != NULL && tit_lane_plan_suits(sheet->lanes, count)) {
        memcpy(b.groups, groups, count * sizeof *groups);
        status = tit_lanes_read(context, sheet, sheet->lanes, &b);
        for (uint32_t i = 0; i < count; ++i) {
            const tit_area a = tit_area_of_group(&sheet->header, groups[i]);
            targets[i] = (tit_lane_target){
                .mixed = mixed_at(sheet, a.left, a.top),
                .mixed_stride = (ptrdiff_t)sheet->header.width * PLACES,
                .part = {.width = a.width, .height = a.height},
            };
            memcpy(targets[i].planes, sheet->mixed_planes, sizeof targets[i].planes);
        }
        if (status == TITELLUS_OK) {
            tit_lanes_store(&b, tit_plane_count(&context->kinds), targets);
        }
        tit_lanes_close(context->guard, &b);
    }
    for (uint32_t i = 0; i < count && status == TITELLUS_OK; ++i) {
        if (b.done[i]) {
            sheet->mixes[groups[i]] = TIT_MIX_DONE;
        } else {
            status = read_group(context, sheet, groups[i]);
        }
    }
    return status;
}

bool tit_sheet_has(const tit_read_frame *sheet, uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    const tit_frame_header *f = &sheet->header;
    if (sheet->mixed == NULL) {
        return false;
    }
    for (uint32_t y = top / f->group_dim; y <= (top + height - 1U) / f->group_dim; ++y) {
        for (uint32_t x = left / f->group_dim; x <= (left + width - 1U) / f->group_dim; ++x) {
            if (sheet->mixes[y * f->columns + x] != TIT_MIX_DONE) {
                return false;
            }
        }
    }
    return true;
}
