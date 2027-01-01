#include "read_frame.h"

#include <stddef.h>
#include <string.h>

#include "read_lanes.h"
#include "read_slopes.h"
#include "read_transform.h"

enum {
    GLOBAL_NODES_LEAST = 1024,
    SAMPLES_PER_NODE = 16,
    LOWEST_SHIFT = 3, /* planes halved this often come with the groups of the lowest frequencies */
};

tit_area tit_area_of_group(const tit_frame_header *f, uint32_t group) {
    const uint32_t left = group % f->columns * f->group_dim;
    const uint32_t top = group / f->columns * f->group_dim;
    const uint32_t width = f->width - left;
    const uint32_t height = f->height - top;
    return (tit_area){
        .left = left,
        .top = top,
        .width = (width < f->group_dim) ? width : f->group_dim,
        .height = (height < f->group_dim) ? height : f->group_dim,
    };
}

tit_area tit_area_meet(tit_area a, tit_area b) {
    const uint32_t left = (a.left > b.left) ? a.left : b.left;
    const uint32_t top = (a.top > b.top) ? a.top : b.top;
    const uint32_t right = (a.left + a.width < b.left + b.width) ? a.left + a.width : b.left + b.width;
    const uint32_t bottom = (a.top + a.height < b.top + b.height) ? a.top + a.height : b.top + b.height;
    if (right <= left || bottom <= top) {
        return (tit_area){0};
    }
    return (tit_area){.left = left, .top = top, .width = right - left, .height = bottom - top};
}

/* The numbers that the format gives to the streams of a frame. */
static uint32_t low_stream(const tit_frame_header *f, uint32_t group) {
    return 1U + tit_frame_low_groups(f) + group;
}

static uint32_t group_stream(const tit_frame_header *f, uint32_t pass, uint32_t group) {
    return 1U + 3U * tit_frame_low_groups(f) + TIT_QUANT_TABLES + tit_frame_groups(f) * pass + group;
}

static titellus_status open_section(const tit_frame_context *c, const tit_frame_header *f, uint32_t section,
                                    tit_in *in) {
    const tit_frame_section s = f->sections[section];
    if (s.at > c->size || s.size > c->size - s.at) {
        return TITELLUS_CUT_OFF;
    }
    *in = tit_in_open(c->data + s.at, s.size);
    return TITELLUS_OK;
}

/* A frame is local when its groups hold all that is not a palette, and no transform mixes what they hold. */
static bool is_local(const tit_read_frame *frame) {
    const tit_modular *m = &frame->shared;
    if (frame->here > m->meta) {
        return false;
    }
    for (uint32_t i = 0; i < m->transform_count; ++i) {
        const tit_transform *t = &m->transforms[i];
        if (!tit_transform_is_local(t) || t->on_palettes) {
            return false;
        }
    }
    return true;
}

/* Planes that were halved too often have no samples in some groups, which the format forbids. */
static bool are_groups_sound(const tit_read_frame *frame) {
    const tit_modular *m = &frame->shared;
    for (uint32_t i = frame->here; i < m->count; ++i) {
        const tit_plane *p = &m->planes[i];
        const int32_t least = (p->shift_x < p->shift_y) ? p->shift_x : p->shift_y;
        const int32_t most = (p->shift_x < p->shift_y) ? p->shift_y : p->shift_x;
        const uint32_t dim = frame->header.group_dim * ((least >= LOWEST_SHIFT) ? TIT_LOW_GROUPS : 1U);
        if (!tit_plane_is_empty(p) && (least < 0 || most > 31 || dim >> most == 0U)) {
            return false;
        }
    }
    return true;
}

/* Whether a sheet is all read here, since it is one group. */
static bool is_small_sheet(const tit_read_frame *frame) {
    return frame->header.keeps_itself && frame->here == frame->shared.count;
}

/*
 * Whether all that is read here, a palette or a small sheet, takes long enough for other threads to begin with other
 * groups meanwhile.
 */
static bool may_wait(const tit_read_frame *frame) {
    enum { LEAST_LATE = 1 << 11 }; /* samples */
    const tit_modular *m = &frame->shared;
    uint64_t samples = 0;
    for (uint32_t i = 0; i < frame->here; ++i) {
        samples += (uint64_t)m->planes[i].width * m->planes[i].height;
    }
    const bool is_palette = frame->here == 1U && m->meta == 1U && m->transform_count == 1U;
    return (is_palette || is_small_sheet(frame)) && samples >= LEAST_LATE;
}

titellus_status tit_frame_read_late(const tit_frame_context *c, tit_read_frame *frame) {
    if (!frame->is_late) {
        return TITELLUS_OK;
    }
    frame->is_late = false;
    return tit_modular_read_planes(c->guard, &frame->late, &frame->shared, frame->here, 0U, frame->coding);
}

static titellus_status open_shared(const tit_frame_context *c, tit_in *in, bool may_be_late, tit_read_frame *frame) {
    const tit_frame_header *f = &frame->header;
    const uint32_t planes = tit_plane_count(&c->kinds);
    tit_modular *m = &frame->shared;
    titellus_status status = TITELLUS_OK;
    if (tit_in_flag(in)) {
        const uint64_t samples = (uint64_t)f->width * f->height * planes;
        frame->coding = tit_guard_calloc(c->guard, 1U, sizeof *frame->coding);
        status = (frame->coding == NULL)
                     ? tit_guard_status(c->guard)
                     : tit_coding_read(c->guard, in, GLOBAL_NODES_LEAST + samples / SAMPLES_PER_NODE, frame->coding);
    }
    tit_modular_open(m, c->kinds.depth);
    for (uint32_t i = 0; i < planes && status == TITELLUS_OK; ++i) {
        status = tit_modular_insert(c->guard, m, i, (tit_plane){.width = f->width, .height = f->height});
    }
    if (status == TITELLUS_OK) {
        status = tit_modular_read_front(c->guard, in, m);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    frame->here = tit_modular_here(m, f->group_dim);
    frame->late = *in;
    frame->is_late = true;
    status = (may_be_late && may_wait(frame)) ? TITELLUS_OK : tit_frame_read_late(c, frame);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!are_groups_sound(frame)) {
        return TITELLUS_DAMAGED;
    }
    frame->local = is_local(frame);
    for (uint32_t i = frame->here; i < m->count && !frame->local; ++i) {
        status = tit_plane_reserve(c->guard, &m->planes[i], true);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

/* Goes past how coarse the lowest frequencies are, which no lossless frame uses. False unless these are sizes. */
static bool skip_steps(tit_in *in) {
    enum { LEAST = 0x16, INFINITE = 0x7C00 }; /* all readers refuse steps below 1e-8 times 128 */
    bool ok = true;
    if (!tit_in_flag(in)) {
        for (uint32_t i = 0; i < 3U; ++i) {
            const uint32_t half = tit_in_read(in, 16U);
            ok &= half >= LEAST && half < INFINITE;
        }
    }
    return ok;
}

titellus_status tit_frame_open(const tit_frame_context *c, const tit_frame_header *const *slots, bool may_be_late,
                               tit_read_frame *frame) {
    tit_in in;
    titellus_status status = open_section(c, &frame->header, 0U, &in);
    if (status == TITELLUS_OK && frame->header.has_patches) {
        status = tit_patches_read(c->guard, &in, &frame->header, slots, c->kinds.extras, &frame->patches);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!skip_steps(&in)) {
        return TITELLUS_DAMAGED;
    }
    frame->opened = true;
    status = open_shared(c, &in, may_be_late, frame);
    if (status == TITELLUS_OK) {
        status = tit_lane_plan_open(c, frame, &frame->lanes);
    }
    if (status == TITELLUS_OK && (frame->lanes == NULL || frame->lanes->numbers == NULL) && !is_small_sheet(frame)) {
        status = tit_frame_read_late(c, frame);
    }
    return (status == TITELLUS_OK && frame->lanes == NULL) ? tit_slope_lanes_open(c, frame, &frame->slopes) : status;
}

void tit_frame_forget(tit_guard *guard, tit_read_frame *frame, uint32_t planes) {
    for (uint32_t i = 0; frame->kept != NULL && i < planes; ++i) {
        if (!frame->kept[i].borrowed) {
            tit_guard_free(guard, frame->kept[i].data);
        }
    }
    tit_guard_free(guard, frame->kept);
    frame->kept = NULL;
}

void tit_frame_reset(tit_guard *guard, tit_read_frame *frame, uint32_t planes) {
    tit_frame_forget(guard, frame, planes);
    tit_guard_free(guard, frame->has);
    tit_guard_free(guard, frame->ink);
    tit_guard_free(guard, frame->mixes);
    tit_tints_close(guard, &frame->tints);
    tit_lane_plan_close(guard, frame->lanes);
    tit_slope_lanes_close(guard, frame->slopes);
    tit_modular_close(guard, &frame->shared);
    tit_patches_close(guard, &frame->patches);
    if (frame->coding != NULL) {
        tit_coding_close(guard, frame->coding);
        tit_guard_free(guard, frame->coding);
    }
    const size_t kept = offsetof(tit_read_frame, opened);
    memset((uint8_t *)frame + kept, 0, sizeof *frame - kept);
}

void tit_frame_close(tit_guard *guard, tit_read_frame *frame, uint32_t planes) {
    tit_frame_reset(guard, frame, planes);
    tit_frame_header_close(guard, &frame->header);
}

/* The part of a plane that belongs to an area of the frame. */
static tit_area area_in_plane(const tit_plane *p, tit_area group) {
    const tit_area a = {
        .left = group.left >> p->shift_x,
        .top = group.top >> p->shift_y,
        .width = group.width >> p->shift_x,
        .height = group.height >> p->shift_y,
    };
    return tit_area_meet(a, (tit_area){.width = p->width, .height = p->height});
}

/* The planes that come with a pass are those halved at least and at most this often. */
typedef struct shift_range {
    int32_t least;
    int32_t most;
} shift_range;

static bool is_in_range(const tit_plane *p, shift_range range) {
    const int32_t shift = (p->shift_x < p->shift_y) ? p->shift_x : p->shift_y;
    return shift >= range.least && shift <= range.most;
}

/* Lists the parts of all planes of the range that lie in an area, and reads the front of the stream that holds them. */
static titellus_status open_part(const tit_frame_context *c, const tit_read_frame *frame, uint32_t section,
                                 tit_area area, shift_range range, tit_in *in, tit_modular *part) {
    const tit_modular *shared = &frame->shared;
    tit_modular_open(part, shared->depth);
    for (uint32_t i = frame->here; i < shared->count; ++i) {
        const tit_plane *p = &shared->planes[i];
        const tit_area a = area_in_plane(p, area);
        if (!is_in_range(p, range) || tit_area_is_empty(a)) {
            continue;
        }
        const tit_plane plane = {.width = a.width, .height = a.height, .shift_x = p->shift_x, .shift_y = p->shift_y};
        const titellus_status status = tit_modular_insert(c->guard, part, part->count, plane);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    if (part->count == 0U) {
        return TITELLUS_OK;
    }
    const titellus_status status = open_section(c, &frame->header, section, in);
    return (status == TITELLUS_OK) ? tit_modular_read_front(c->guard, in, part) : status;
}

/* Reads the planes of a part that is open, and undoes the transforms of this stream alone. */
static titellus_status finish_part(const tit_frame_context *c, const tit_read_frame *frame, uint32_t stream, tit_in *in,
                                   tit_modular *part) {
    if (part->count == 0U) {
        return TITELLUS_OK;
    }
    const titellus_status status = tit_modular_read_planes(c->guard, in, part, part->count, stream, frame->coding);
    return (status == TITELLUS_OK) ? tit_modular_undo(c->guard, part) : status;
}

static titellus_status read_part(const tit_frame_context *c, const tit_read_frame *frame, uint32_t section,
                                 uint32_t stream, tit_area area, shift_range range, tit_modular *part) {
    tit_in in = {0};
    const titellus_status status = open_part(c, frame, section, area, range, &in, part);
    return (status == TITELLUS_OK) ? finish_part(c, frame, stream, &in, part) : status;
}

static void copy_plane(const tit_plane *from, tit_plane *to, tit_area a) {
    for (uint32_t y = 0; y < a.height; ++y) {
        memcpy(to->data + (size_t)(a.top + y) * to->stride + a.left, from->data + (size_t)y * from->stride,
               a.width * sizeof *to->data);
    }
}

static titellus_status read_part_to_shared(const tit_frame_context *c, const tit_read_frame *frame, uint32_t section,
                                           uint32_t stream, tit_area area, shift_range range) {
    tit_modular part;
    const titellus_status status = read_part(c, frame, section, stream, area, range, &part);
    uint32_t next = 0;
    for (uint32_t i = frame->here; status == TITELLUS_OK && i < frame->shared.count; ++i) {
        tit_plane *p = &frame->shared.planes[i];
        const tit_area a = area_in_plane(p, area);
        if (is_in_range(p, range) && !tit_area_is_empty(a)) {
            copy_plane(&part.planes[next], p, a);
            next += 1U;
        }
    }
    tit_modular_close(c->guard, &part);
    return status;
}

static shift_range range_of_pass(const tit_frame_header *f, uint32_t pass) {
    return (shift_range){
        .least = f->least_shift[pass],
        .most = ((pass == 0U) ? LOWEST_SHIFT : f->least_shift[pass - 1U]) - 1,
    };
}

/* Low groups come first in the count of groups to be read, and then the others. */
titellus_status tit_frame_read_shared(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group) {
    const tit_frame_header *f = &frame->header;
    const uint32_t low_groups = tit_frame_low_groups(f);
    if (group < low_groups) {
        const uint32_t dim = f->group_dim * TIT_LOW_GROUPS;
        const tit_area area = {
            .left = group % f->low_columns * dim,
            .top = group / f->low_columns * dim,
            .width = dim,
            .height = dim,
        };
        const shift_range range = {.least = LOWEST_SHIFT, .most = INT32_MAX};
        return read_part_to_shared(c, frame, 1U + group, low_stream(f, group), area, range);
    }
    group -= low_groups;
    const tit_area area = {
        .left = group % f->columns * f->group_dim,
        .top = group / f->columns * f->group_dim,
        .width = f->group_dim,
        .height = f->group_dim,
    };
    titellus_status status = TITELLUS_OK;
    for (uint32_t pass = 0; pass < f->passes && status == TITELLUS_OK; ++pass) {
        const uint32_t section = 2U + low_groups + tit_frame_groups(f) * pass + group;
        status = read_part_to_shared(c, frame, section, group_stream(f, pass, group), area, range_of_pass(f, pass));
    }
    return status;
}

titellus_status tit_frame_complete(const tit_frame_context *c, tit_read_frame *frame) {
    const titellus_status status = tit_modular_undo(c->guard, &frame->shared);
    frame->complete = status == TITELLUS_OK;
    return status;
}

/* A view of a group in the planes of a complete frame. */
static titellus_status view_group(const tit_frame_context *c, const tit_read_frame *frame, tit_area a,
                                  tit_modular *samples) {
    tit_modular_open(samples, c->kinds.depth);
    for (uint32_t i = 0; i < tit_plane_count(&c->kinds); ++i) {
        tit_plane p = frame->shared.planes[i];
        p.data += (size_t)a.top * p.stride + a.left;
        p.width = a.width;
        p.height = a.height;
        p.borrowed = true;
        const titellus_status status = tit_modular_insert(c->guard, samples, i, p);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

/* The pass that brings the planes that are not halved. */
static uint32_t full_pass(const tit_frame_header *f) {
    uint32_t pass = 0;
    while (f->least_shift[pass] > 0) {
        pass += 1U;
    }
    return pass;
}

/* Undoes the transforms of the frame for a group whose own ones are undone. */
static titellus_status undo_shared(const tit_frame_context *c, const tit_read_frame *frame, tit_modular *samples) {
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < frame->shared.meta && status == TITELLUS_OK; ++i) {
        tit_plane palette = frame->shared.planes[i];
        palette.borrowed = true;
        status = tit_modular_insert(c->guard, samples, i, palette);
        samples->meta += 1U;
    }
    for (uint32_t i = frame->shared.transform_count; i-- > 0U && status == TITELLUS_OK;) {
        status = tit_transform_undo(c->guard, samples, &frame->shared.transforms[i]);
    }
    return status;
}

titellus_status tit_frame_finish_group(const tit_frame_context *c, const tit_read_frame *frame, tit_modular *part) {
    const titellus_status status = tit_modular_undo(c->guard, part);
    return (status == TITELLUS_OK) ? undo_shared(c, frame, part) : status;
}

titellus_status tit_frame_read_group(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                     tit_modular *samples) {
    const tit_frame_header *f = &frame->header;
    const tit_area area = tit_area_of_group(f, group);
    if (frame->complete) {
        return view_group(c, frame, area, samples);
    }
    const uint32_t pass = full_pass(f);
    const uint32_t section = 2U + tit_frame_low_groups(f) + tit_frame_groups(f) * pass + group;
    const titellus_status status =
        read_part(c, frame, section, group_stream(f, pass, group), area, range_of_pass(f, pass), samples);
    return (status == TITELLUS_OK) ? undo_shared(c, frame, samples) : status;
}

uint32_t tit_frame_group_stream(const tit_frame_header *f, uint32_t group) {
    return group_stream(f, full_pass(f), group);
}

titellus_status tit_frame_open_group(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                     tit_group_stream *stream) {
    const tit_frame_header *f = &frame->header;
    const uint32_t pass = full_pass(f);
    const uint32_t section = 2U + tit_frame_low_groups(f) + tit_frame_groups(f) * pass + group;
    stream->number = group_stream(f, pass, group);
    stream->start = c->data + f->sections[section].at;
    stream->size = (size_t)f->sections[section].size;
    stream->in = (tit_in){0};
    return open_part(c, frame, section, tit_area_of_group(f, group), range_of_pass(f, pass), &stream->in,
                     &stream->part);
}

bool tit_frame_is_indexed(const tit_frame_context *c, const tit_read_frame *frame) {
    const tit_modular *m = &frame->shared;
    const bool is_there = frame->local || (frame->here == m->count && !frame->complete);
    return is_there && m->transform_count == 1U && m->transforms[0].kind == TIT_TRANSFORM_PALETTE &&
           m->transforms[0].deltas == 0U && m->transforms[0].planes == tit_plane_count(&c->kinds);
}

static void hand_on_rows(const tit_plane *p, const tit_row_sink *sink) {
    for (uint32_t y = 0; y < p->height; ++y) {
        sink->take(sink->context, y, p->data + (size_t)y * p->stride, 0U, p->width);
    }
}

titellus_status tit_frame_read_indices(const tit_frame_context *c, const tit_read_frame *frame, uint32_t group,
                                       const tit_row_sink *sink) {
    if (!frame->local) {
        hand_on_rows(&frame->shared.planes[1], sink);
        return TITELLUS_OK;
    }
    tit_group_stream s;
    titellus_status status = tit_frame_open_group(c, frame, group, &s);
    if (status == TITELLUS_OK && s.part.transform_count == 0U) {
        status = tit_modular_read_rows(c->guard, &s.in, &s.part, s.number, frame->coding, sink);
    } else if (status == TITELLUS_OK) {
        status = finish_part(c, frame, s.number, &s.in, &s.part);
        if (status == TITELLUS_OK) {
            hand_on_rows(&s.part.planes[0], sink);
        }
    }
    tit_modular_close(c->guard, &s.part);
    return status;
}
