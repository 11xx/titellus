#include "titellus-recording.h"

#include <stdatomic.h>
#include <stdlib.h>

#include <unistd.h>

#include "layout.h"
#include "play_canvas.h"
#include "read_container.h"
#include "read_profile.h"

enum {
    MEMORY_LEAST = 1 << 28,
    MEMORY_PER_PIXEL = 64,
    WORK_LEAST = 1 << 24,
    WORK_PER_SAMPLE = 64, /* so many frames of the picture's size may lie on each other */
    WORK_PER_BYTE = 1024,
    HEAP_SHARE = 4, /* one part in so many of the memory for a heap */
    NEWEST = 1024, /* a power of two, more than the frames that recorders let pass between full ones */
};

#define HEAP_LEAST ((size_t)1 << 23U)

/* Frames that are shown together: sheets, frames without a time of their own, and the one that has it. */
typedef struct moment {
    uint64_t at; /* where they start in the codestream */
    uint64_t start; /* in ticks */
    uint32_t ticks;
    bool is_last;
    bool may_be_full; /* as far as headers tell */
    bool is_full; /* and beyond doubt */
} moment;

/* The newest moments that may be full, since the last one that is so beyond doubt. */
typedef struct moments {
    moment items[NEWEST]; /* a ring */
    uint64_t count; /* of all that were noted, also those that others have taken the place of */
} moments;

struct titellus_player {
    tit_guard guard;
    tit_codestream stream;
    tit_stage stage;
    uint64_t first; /* where the frames start */
    uint64_t at; /* the next one */
    uint64_t time; /* when it is shown */
    bool is_at_end;
    bool is_lost; /* the stage was left half done, and has to be made anew for the time that is wanted */
    uint64_t wanted;
    moments newest; /* while it goes to a time */
};

static size_t add_sizes(size_t a, size_t b) {
    return (b > SIZE_MAX - a) ? SIZE_MAX : a + b;
}

static uint32_t most_threads(const titellus_options *options) {
    uint32_t threads = (options != NULL) ? options->threads : 0U;
    if (threads == 0U) {
        const long cores = sysconf(_SC_NPROCESSORS_ONLN);
        threads = (cores > 0) ? (uint32_t)cores : 1U;
    }
    return (threads > TIT_MAX_THREADS) ? TIT_MAX_THREADS : threads;
}

/* Decides what reading may take, once the size of the picture is known. */
static void set_limits(titellus_player *p, size_t size, const titellus_options *options) {
    const tit_picture_header *h = &p->stage.drawing.picture;
    const uint64_t pixels = (uint64_t)h->width * h->height;
    const size_t for_pixels = (pixels > SIZE_MAX / MEMORY_PER_PIXEL) ? SIZE_MAX : (size_t)pixels * MEMORY_PER_PIXEL;
    const size_t plenty = add_sizes(add_sizes(MEMORY_LEAST, for_pixels), size);
    if (options == NULL || options->memory == 0U) {
        p->guard.memory = plenty;
    }
    p->stage.drawing.is_tight = p->guard.memory < plenty;
    /* A heap keeps what it once had, so what it may take is set aside. */
    const size_t share = p->guard.memory / HEAP_SHARE;
    p->stage.drawing.heap_size = (share < HEAP_LEAST) ? 0U : share;
    p->guard.memory -= p->stage.drawing.heap_size;
}

static titellus_status read_front(titellus_player *p, const uint8_t *file, size_t size) {
    tit_drawing *d = &p->stage.drawing;
    titellus_status status = tit_codestream_open(&p->guard, file, size, &p->stream);
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_in in = tit_in_open(p->stream.data, p->stream.size);
    status = tit_picture_header_read(&in, &d->picture);
    if (status != TITELLUS_OK) {
        return status;
    }
    const tit_picture_header *h = &d->picture;
    if (!h->supported || !h->has_animation || h->has_preview || h->orientation != 1U || h->depth > 8U ||
        h->is_multiplied) {
        return TITELLUS_UNSUPPORTED;
    }
    if (h->has_profile) {
        status = tit_profile_skip(&p->guard, &in, NULL);
        if (status != TITELLUS_OK || !tit_in_align(&in)) {
            return (status != TITELLUS_OK) ? status : TITELLUS_DAMAGED;
        }
    }
    p->first = (uint64_t)(tit_in_place(&in) - p->stream.data);
    p->at = p->first;
    d->context = (tit_frame_context){
        .guard = &p->guard,
        .data = p->stream.data,
        .size = p->stream.size,
        .kinds = {.colours = h->colours,
                  .extras = h->extras,
                  .alpha = h->alpha,
                  .depth = h->depth,
                  .extra_depths = h->extra_depths,
                  .extra_is_multiplied = h->extra_is_multiplied},
    };
    return TITELLUS_OK;
}

titellus_status titellus_player_open(const uint8_t *file, size_t size, const titellus_options *options,
                                     titellus_layout layout, titellus_player **player) {
    if (!tit_is_layout(layout) || !tit_layout_is_usual(layout)) {
        return TITELLUS_BAD_ARGUMENT;
    }
    titellus_player *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    const size_t memory = (options != NULL) ? options->memory : 0U;
    tit_guard_init(&p->guard, (memory != 0U) ? memory : add_sizes(MEMORY_LEAST, size), options);
    tit_guard_start(&p->guard, WORK_LEAST + (uint64_t)size * WORK_PER_BYTE);
    p->stage.drawing.context.guard = &p->guard;
    p->stage.drawing.threads = most_threads(options);
    p->stage.layout = layout;
    tit_stage_clear(&p->stage);
    const titellus_status status = read_front(p, file, size);
    if (status != TITELLUS_OK) {
        titellus_player_close(p);
        return status;
    }
    set_limits(p, size, options);
    *player = p;
    return TITELLUS_OK;
}

void titellus_player_close(titellus_player *p) {
    if (p != NULL) {
        tit_stage_close(&p->stage);
        tit_codestream_close(&p->guard, &p->stream);
        free(p);
    }
}

titellus_recording_info titellus_player_info(const titellus_player *p) {
    const tit_picture_header *h = &p->stage.drawing.picture;
    return (titellus_recording_info){
        .width = h->width,
        .height = h->height,
        .ticks = h->ticks,
        .seconds = h->seconds,
        .loops = h->loops,
        .has_other_colours = !h->is_srgb,
    };
}

/* Reads the header of a frame, all of which has to be there. */
static titellus_status read_header(titellus_player *p, uint64_t *at, tit_frame_header *header) {
    const uint64_t from = *at;
    const titellus_status rest = (p->stream.rest != TITELLUS_OK) ? p->stream.rest : TITELLUS_CUT_OFF;
    const titellus_status status =
        tit_frame_header_read(&p->guard, &p->stage.drawing.picture, p->stream.data, p->stream.size, at, false, header);
    if (status == TITELLUS_OK && *at > p->stream.size) {
        tit_frame_header_close(&p->guard, header);
        *at = from;
        return rest;
    }
    return (status == TITELLUS_CUT_OFF) ? rest : status;
}

static bool is_shown(const tit_frame_header *h) {
    return h->type != TIT_FRAME_REFERENCE && h->type != TIT_FRAME_LOW_FREQUENCY && (h->ticks > 0U || h->is_last);
}

/* Goes over the headers of all that is shown together. */
static titellus_status read_moment(titellus_player *p, uint64_t at, uint64_t start, moment *found, uint64_t *next) {
    moment m = {.at = at, .start = start};
    bool is_first = true;
    bool has_ended = false;
    while (!has_ended) {
        tit_frame_header h;
        const titellus_status status = read_header(p, &at, &h);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (h.type != TIT_FRAME_REFERENCE && is_first) {
            bool replaces = h.covers && h.type != TIT_FRAME_LOW_FREQUENCY;
            for (uint32_t i = 0; h.blends != NULL && i <= p->stage.drawing.picture.extras; ++i) {
                replaces = replaces && h.blends[i].mode == TIT_BLEND_REPLACE;
            }
            m.may_be_full = replaces;
            m.is_full = replaces && !h.has_patches;
            is_first = false;
        }
        has_ended = is_shown(&h);
        m.ticks = h.ticks;
        m.is_last = h.is_last;
        tit_frame_header_close(&p->guard, &h);
    }
    *found = m;
    *next = at;
    return TITELLUS_OK;
}

/* Draws all that is shown together with the next frame, without showing it yet. */
static titellus_status draw_moment(titellus_player *p, uint32_t *ticks, bool *is_last) {
    const tit_picture_header *h = &p->stage.drawing.picture;
    const uint64_t samples = (uint64_t)h->width * h->height * tit_plane_count(&p->stage.drawing.context.kinds);
    tit_guard_start(&p->guard, WORK_LEAST + samples * WORK_PER_SAMPLE);
    p->is_lost = true;
    uint64_t at = p->at;
    bool has_ended = false;
    while (!has_ended) {
        const uint64_t from = at;
        tit_frame_header header;
        titellus_status status = read_header(p, &at, &header);
        if (status != TITELLUS_OK) {
            p->is_lost = from != p->at;
            return status;
        }
        atomic_fetch_add(&p->guard.work, (int64_t)((at - from) * WORK_PER_BYTE));
        has_ended = is_shown(&header);
        *ticks = header.ticks;
        *is_last = header.is_last;
        status = tit_stage_put(&p->stage, &header);
        tit_frame_header_close(&p->guard, &header);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    p->is_lost = false;
    p->at = at;
    p->time += *ticks;
    p->is_at_end = *is_last;
    return TITELLUS_OK;
}

static void start_at(titellus_player *p, const moment *m) {
    tit_stage_clear(&p->stage);
    p->stage.is_partial = m->at != p->first;
    p->at = m->at;
    p->time = m->start;
    p->is_at_end = false;
    p->is_lost = false;
}

static titellus_status draw_until(titellus_player *p, uint64_t at) {
    titellus_status status = TITELLUS_OK;
    while (p->at < at && status == TITELLUS_OK) {
        uint32_t ticks;
        bool is_last;
        status = draw_moment(p, &ticks, &is_last);
    }
    return status;
}

/*
 * Draws all from a full frame up to a place. Should some of it need what was there before after all, everything is
 * drawn from the start.
 */
static titellus_status go_from(titellus_player *p, const moment *full, uint64_t at) {
    start_at(p, full);
    titellus_status status = draw_until(p, at);
    if (status == TITELLUS_DAMAGED && p->stage.is_partial) {
        start_at(p, &(moment){.at = p->first});
        status = draw_until(p, at);
    }
    return status;
}

/* Whether the first picture of a moment takes patches only from the sheets in front of it. */
static bool is_full(titellus_player *p, const moment *m) {
    if (m->is_full || !m->may_be_full) {
        return m->is_full;
    }
    tit_frame_header headers[TIT_SLOTS] = {{0}};
    const tit_frame_header *slots[TIT_SLOTS] = {NULL};
    tit_frame_header h = {0};
    uint64_t at = m->at;
    bool is_sound = read_header(p, &at, &h) == TITELLUS_OK;
    while (is_sound && h.type == TIT_FRAME_REFERENCE) {
        tit_frame_header_close(&p->guard, &headers[h.slot]);
        headers[h.slot] = h;
        slots[h.slot] = &headers[h.slot];
        h = (tit_frame_header){0};
        is_sound = read_header(p, &at, &h) == TITELLUS_OK;
    }
    if (is_sound) {
        tit_patches patches;
        tit_in in = tit_in_open(p->stream.data + h.sections[0].at, h.sections[0].size);
        is_sound =
            tit_patches_read(&p->guard, &in, &h, slots, p->stage.drawing.context.kinds.extras, &patches) == TITELLUS_OK;
        tit_patches_close(&p->guard, &patches);
    }
    tit_frame_header_close(&p->guard, &h);
    for (uint32_t i = 0; i < TIT_SLOTS; ++i) {
        tit_frame_header_close(&p->guard, &headers[i]);
    }
    tit_guard_start(&p->guard, WORK_LEAST + (uint64_t)p->stream.size * WORK_PER_BYTE);
    return is_sound;
}

/* Notes a moment that may be full. All before one that is so beyond doubt are of no use any more. */
static void note_moment(moments *list, const moment *m) {
    list->count = m->is_full ? 0U : list->count;
    list->items[list->count % NEWEST] = *m;
    list->count += 1U;
}

/* Goes over the moments behind this one up to that which is shown at a time, or the last, and notes those of use. */
static titellus_status find_time(titellus_player *p, uint64_t time, moment *m, uint64_t *next, uint64_t *start) {
    titellus_status status = TITELLUS_OK;
    p->newest.count = 0;
    while (status == TITELLUS_OK && !m->is_last) {
        /* A frame counts little here, but the caller may want to stop. */
        status = tit_guard_spend(&p->guard, 1U) ? TITELLUS_OK : tit_guard_status(&p->guard);
        status = (status == TITELLUS_OK) ? read_moment(p, *next, *start, m, next) : status;
        if (status == TITELLUS_OK && m->may_be_full) {
            note_moment(&p->newest, m);
        }
        if (status != TITELLUS_OK || m->start + m->ticks > time) {
            break;
        }
        *start = m->start + m->ticks;
    }
    return status;
}

/*
 * Finds the last full moment among those that were noted. Should none of them be one, those that were forgotten since
 * then are gone over again from this one on, and looked at one by one. Full stays as it is if there is none.
 */
static titellus_status find_full(titellus_player *p, moment from, moment *full, bool *has_full) {
    const moments *list = &p->newest;
    const uint32_t kept = (list->count < NEWEST) ? (uint32_t)list->count : NEWEST;
    for (uint32_t i = 0; i < kept; ++i) {
        const moment *m = &list->items[(list->count - 1U - i) % NEWEST];
        if (is_full(p, m)) {
            *full = *m;
            *has_full = true;
            return TITELLUS_OK;
        }
    }
    if (list->count == kept) {
        return TITELLUS_OK;
    }
    const uint64_t end = list->items[list->count % NEWEST].at;
    uint64_t at = from.at;
    titellus_status status = TITELLUS_OK;
    while (status == TITELLUS_OK && at < end) {
        status = tit_guard_spend(&p->guard, 1U) ? TITELLUS_OK : tit_guard_status(&p->guard);
        status = (status == TITELLUS_OK) ? read_moment(p, at, from.start, &from, &at) : status;
        if (status == TITELLUS_OK && is_full(p, &from)) {
            *full = from;
            *has_full = true;
        }
        from.start += from.ticks;
    }
    return status;
}

static titellus_status seek(titellus_player *p, uint64_t time) {
    const bool goes_on = !p->is_lost && p->time <= time; /* what has been drawn is of use */
    const moment from = {
        .at = goes_on ? p->at : p->first, .start = goes_on ? p->time : 0U, .is_last = goes_on && p->is_at_end};
    const moment first = {.at = p->first, .may_be_full = true, .is_full = true};
    tit_guard_start(&p->guard, WORK_LEAST + (uint64_t)p->stream.size * WORK_PER_BYTE);
    moment m = from;
    uint64_t next = m.at;
    uint64_t start = m.start;
    titellus_status status = find_time(p, time, &m, &next, &start);
    const bool is_behind = status == TITELLUS_OK && m.start + m.ticks <= time;
    if (is_behind || (status != TITELLUS_OK && status != TITELLUS_NO_MEMORY && status != TITELLUS_CANCELLED &&
                      status != TITELLUS_TOO_LARGE)) {
        /* There is no such time: what comes next is the end, or what is wrong with the file. */
        p->at = next;
        p->time = start;
        p->is_at_end = is_behind;
        p->is_lost = false;
        tit_stage_clear(&p->stage);
        p->stage.is_partial = true;
        return TITELLUS_OK;
    }
    moment full = first;
    bool has_full = !goes_on;
    status = (status == TITELLUS_OK) ? find_full(p, from, &full, &has_full) : status;
    if (status == TITELLUS_OK) {
        status = has_full ? go_from(p, &full, m.at) : draw_until(p, m.at);
        if (status == TITELLUS_DAMAGED && !has_full && p->stage.is_partial) {
            status = go_from(p, &first, m.at);
        }
    }
    return status;
}

titellus_status titellus_player_seek(titellus_player *p, uint64_t time) {
    p->wanted = time;
    const titellus_status status = seek(p, time);
    p->is_lost = p->is_lost || status != TITELLUS_OK;
    tit_stage_forget_shown(&p->stage);
    return status;
}

titellus_status titellus_player_next(titellus_player *p, uint8_t *pixels, size_t stride, titellus_shown *shown) {
    if (stride / tit_layout_bytes(p->stage.layout) < p->stage.drawing.picture.width) {
        return TITELLUS_BAD_ARGUMENT;
    }
    if (p->is_lost) {
        const titellus_status status = titellus_player_seek(p, p->wanted);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    if (p->is_at_end) {
        *shown = (titellus_shown){.is_end = true, .start = p->time};
        return TITELLUS_OK;
    }
    const uint64_t start = p->time;
    const uint64_t at = p->at;
    p->wanted = start;
    uint32_t ticks = 0;
    bool is_last = false;
    titellus_status status = draw_moment(p, &ticks, &is_last);
    if (status == TITELLUS_DAMAGED && p->stage.is_partial) {
        status = go_from(p, &(moment){.at = p->first}, at);
        tit_stage_forget_shown(&p->stage);
        status = (status == TITELLUS_OK) ? draw_moment(p, &ticks, &is_last) : status;
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    tit_area changed;
    status = tit_stage_show(&p->stage, pixels, stride, &changed);
    *shown = (titellus_shown){
        .start = start,
        .ticks = ticks,
        .changed = {.left = changed.left, .top = changed.top, .width = changed.width, .height = changed.height},
    };
    return status;
}
