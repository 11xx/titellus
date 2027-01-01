#include "titellus-recording.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

#include "format.h"
#include "layout.h"
#include "memory.h"
#include "record_boxes.h"
#include "record_frame.h"
#include "record_glyphs.h"
#include "record_moves.h"
#include "record_sums.h"
#include "whole.h"
#include "write.h"

/*
 * Frames are of three kinds. A full one is a still picture, kept as it is coded in SAVED_SLOT. A moved one covers all
 * the picture too, put together from pieces of the saved one and what is new. A placed one lies on the frame before,
 * which has to be kept in SHOWN_SLOT for it. The format keeps a frame in one of these ways only. A placed one can also
 * be added to that frame, which may be the smaller way where much has changed a little.
 */
enum {
    MIDDLE_SLOT = 1, /* the flat sheet of such sums, as long as no other needs it */
    SHOWN_SLOT = 2,
    SAVED_SLOT = 3,
    PICTURES = 3,
    WHOLE_THREADS = 6, /* that are started for a photograph before it is known how much work it is */
    MOST_TICKS_PER_SECOND = 1 << 30,
    DEFAULT_SECONDS = 10, /* between full frames */
    MOVE_AREA = 1 << 14, /* pixels that have changed, from which on it is worth looking for moves */
    SMALL_PIXELS = 1 << 16, /* below which one thread is as fast as many */
    SMALL_GAPS = 1 << 18, /* the same for what is written of a picture that is put together from moves */
    TRIED_PIXELS = 1 << 14, /* up to which every way to write a picture is tried */
    PIXEL_BYTES = 4,
    MOST_SUMS = 10000, /* on top of each other: each may be off by 2^-24 in readers that keep fractions */
    MOST_BYTES = 64, /* for each pixel, that any one array may take */
};

struct titellus_recorder {
    titellus_recording recording;
    titellus_options options;
    titellus_sink sink;
    titellus_layout layout; /* of the pictures here */
    tit_screen pictures[PICTURES];
    uint64_t last_stamp;
    const tit_screen *shown; /* the frame before, or null */
    const tit_screen *saved; /* what the players have in SAVED_SLOT, which may be the same */
    bool is_shown_kept; /* the players have it in SHOWN_SLOT */
    uint32_t middle_width; /* of the sheet in MIDDLE_SLOT, or 0 if it holds something else */
    uint32_t middle_height;
    uint32_t sums; /* since the last full frame */
    titellus_rectangle film; /* where the last change was that looked like one, if it was the frame before */
    tit_move_finder *finder;
    tit_glyph_book *book;
    tit_masked masked;
    tit_heap *heap; /* of the writer of still pictures, kept so that the system need not find its memory anew */
    tit_moves moves;
    tit_bits out; /* on its way to the sink */
    tit_waiting_frame waiting; /* the frame before */
    uint64_t since_full; /* ticks */
    titellus_status status; /* the first failure */
    bool is_finished;
};

titellus_status titellus_recorder_open(const titellus_recording *recording, const titellus_options *options,
                                       const titellus_sink *sink, titellus_recorder **recorder) {
    const uint32_t width = recording->width;
    const uint32_t height = recording->height;
    if (width == 0U || height == 0U || !tit_is_layout(recording->layout) || !tit_layout_is_usual(recording->layout) ||
        tit_layout_has_alpha(recording->layout) || recording->ticks_per_second == 0U ||
        recording->ticks_per_second > MOST_TICKS_PER_SECOND) {
        return TITELLUS_BAD_ARGUMENT;
    }
    if ((uint64_t)width * height > SIZE_MAX / MOST_BYTES || width > INT32_MAX / 2 || height > INT32_MAX / 2) {
        return TITELLUS_TOO_LARGE;
    }
    titellus_recorder *r = calloc(1, sizeof *r);
    if (r == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    r->recording = *recording;
    r->options = (options != NULL) ? *options : (titellus_options){0};
    r->sink = *sink;
    r->layout = tit_layout_is_swapped(recording->layout) ? TITELLUS_BGRX : TITELLUS_RGBX;
    if (recording->full_ticks == 0U) {
        const uint64_t ticks = (uint64_t)recording->ticks_per_second * DEFAULT_SECONDS;
        r->recording.full_ticks = (ticks > UINT32_MAX) ? UINT32_MAX : (uint32_t)ticks;
    }
    bool ok = true;
    for (uint32_t i = 0; i < PICTURES; ++i) {
        r->pictures[i] = (tit_screen){
            .pixels = malloc((size_t)width * height * sizeof *r->pictures[i].pixels),
            .stamps = calloc(tit_block_count(height), sizeof *r->pictures[i].stamps),
        };
        ok = ok && r->pictures[i].pixels != NULL && r->pictures[i].stamps != NULL;
    }
    r->masked.pixels = malloc((size_t)width * height * sizeof *r->masked.pixels);
    ok = ok && r->masked.pixels != NULL;
    r->finder = tit_move_finder_open(width, height);
    r->book = tit_glyph_book_open(width, height);
    const uint32_t threads = tit_write_threads(options, width, height);
    r->heap = tit_heap_open((threads < TIT_MAX_THREADS) ? threads : TIT_MAX_THREADS, TIT_HEAP_UNLIMITED);
    const tit_recording_header header = {
        .width = width,
        .height = height,
        .ticks_per_second = recording->ticks_per_second,
        .loops = recording->loops,
    };
    if (!ok || r->heap == NULL || r->finder == NULL || r->book == NULL || !tit_put_recording_header(&r->out, &header)) {
        titellus_recorder_close(r);
        return TITELLUS_NO_MEMORY;
    }
    *recorder = r;
    return TITELLUS_OK;
}

void titellus_recorder_close(titellus_recorder *r) {
    if (r == NULL) {
        return;
    }
    for (uint32_t i = 0; i < PICTURES; ++i) {
        free(r->pictures[i].pixels);
        free(r->pictures[i].stamps);
    }
    free(r->masked.pixels);
    tit_move_finder_close(r->finder);
    tit_glyph_book_close(r->book);
    tit_heap_close(r->heap);
    tit_drop(r->moves.items);
    tit_drop(r->out.data);
    tit_drop(r->waiting.body.data);
    free(r);
}

/* A picture that is neither the frame before nor the saved one. */
static tit_screen *free_picture(titellus_recorder *r) {
    uint32_t i = 0;
    while (&r->pictures[i] == r->shown || &r->pictures[i] == r->saved) {
        i += 1U;
    }
    return &r->pictures[i];
}

static const float surely_photo = FLT_MAX; /* so it has neither sheets nor a palette, whatever it is */
static const float maybe_photo = 1.0F; /* and is tried as a drawing too */

/* A still picture in a single frame. */
static titellus_status write_whole(const titellus_picture *picture, const titellus_options *options, float map_cost,
                                   tit_heap *heap, uint8_t **file, size_t *size) {
    tit_pool *pool = tit_pool_open(tit_write_threads(options, picture->width, picture->height), WHOLE_THREADS, heap);
    if (pool == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    tit_pool_watch(pool, options->cancelled, options->cancel_context);
    const tit_format format = tit_usual_format(false);
    const tit_view view = {
        .pixels = picture->pixels,
        .stride = picture->stride,
        .width = picture->width,
        .height = picture->height,
        .bytes = PIXEL_BYTES,
        .ignored = 0xFF000000U,
        .is_swapped = tit_layout_is_swapped(picture->layout),
        .format = &format,
    };
    const tit_region all = {.width = view.width, .height = view.height, .map_cost = map_cost};
    tit_file parts = {0};
    size_t joined_size = 0;
    uint8_t *joined = NULL;
    if (tit_add_whole(&parts, pool, &view, &all, false, TIT_WHOLE_HURRIED)) {
        joined = tit_join_file(pool, &parts, &joined_size);
    }
    const bool stopped = tit_pool_is_stopped(pool);
    tit_pool_close(pool);
    if (joined == NULL || stopped) {
        free(joined);
        return stopped ? TITELLUS_CANCELLED : TITELLUS_NO_MEMORY;
    }
    *file = joined;
    *size = joined_size;
    return TITELLUS_OK;
}

/* Writes a still picture with the memory that is kept for that. A map cost of 0 leaves the choice to the writer. */
static titellus_status write_still(titellus_recorder *r, const titellus_picture *picture,
                                   const titellus_options *options, float map_cost, uint8_t **file, size_t *size) {
    tit_heap_worker *former = tit_heap_enter(r->heap, 0U);
    const titellus_status status = (map_cost == 0.0F) ? tit_write_from_heap(picture, options, r->heap, file, size)
                                                      : write_whole(picture, options, map_cost, r->heap, file, size);
    tit_heap_leave(former);
    tit_heap_reset(r->heap);
    return status;
}

/*
 * Codes a part of a picture as a still one and makes that the frame that waits. For the map cost see tit_region; 0
 * leaves it to the writer to find out what the picture is.
 */
static titellus_status code_frame(titellus_recorder *r, const uint32_t *pixels, titellus_rectangle part, float map_cost,
                                  const tit_reframing *how) {
    const titellus_picture picture = {
        .pixels = (const uint8_t *)(pixels + (size_t)part.top * r->recording.width + part.left),
        .stride = (size_t)r->recording.width * PIXEL_BYTES,
        .width = part.width,
        .height = part.height,
        .layout = r->layout,
    };
    const uint64_t area = (uint64_t)part.width * part.height;
    const bool is_moved = how->moves != NULL && !how->showing.is_placed;
    const uint64_t open = is_moved ? tit_move_gaps(r->finder)->area : area; /* the rest is flat */
    titellus_options options = r->options;
    options.threads = (area < SMALL_PIXELS || (is_moved && open < SMALL_GAPS)) ? 1U : options.threads;
    uint8_t *file = NULL;
    size_t size = 0;
    titellus_status status = write_still(r, &picture, &options, map_cost, &file, &size);
    if (status == TITELLUS_OK && map_cost == 0.0F && area <= TRIED_PIXELS) {
        uint8_t *other = NULL;
        size_t other_size = 0;
        status = write_still(r, &picture, &options, maybe_photo, &other, &other_size);
        if (status == TITELLUS_OK && other_size < size) {
            titellus_free(file);
            file = other;
            size = other_size;
        } else {
            titellus_free(other);
        }
    }
    bool fits = false;
    status = (status == TITELLUS_OK) ? tit_reframe(file, size, how, &r->out, &r->waiting, &fits) : status;
    titellus_free(file);
    if (status == TITELLUS_OK && !fits) {
        file = NULL;
        status = write_still(r, &picture, &options, surely_photo, &file, &size);
        status = (status == TITELLUS_OK) ? tit_reframe(file, size, how, &r->out, &r->waiting, &fits) : status;
        titellus_free(file);
    }
    r->middle_width = ((r->waiting.taken >> MIDDLE_SLOT & 1U) != 0U) ? 0U : r->middle_width;
    return status;
}

static titellus_rectangle whole(const titellus_recorder *r) {
    return (titellus_rectangle){.width = r->recording.width, .height = r->recording.height};
}

static titellus_status code_full(titellus_recorder *r, const tit_screen *now) {
    const tit_reframing how = {
        .showing = {.slot = SAVED_SLOT, .keeps_itself = true},
        .sheet_slots = SAVED_SLOT,
    };
    tit_move_finder_forget(r->finder);
    tit_glyph_book_forget(r->book);
    r->saved = now;
    r->is_shown_kept = false;
    r->since_full = 0;
    r->sums = 0;
    r->middle_width = 0; /* players that begin here do not have it */
    return code_frame(r, now->pixels, whole(r), 0.0F, &how);
}

/* Puts the frame together from the moves. It is saved anew when much has moved, since more of that may well come. */
static titellus_status code_moved(titellus_recorder *r, const tit_screen *now, bool is_saved) {
    const tit_reframing how = {
        .showing = {.slot = is_saved ? SAVED_SLOT : SHOWN_SLOT, .keeps_itself = is_saved},
        .moves = &r->moves,
        .moves_slot = SAVED_SLOT,
        .sheet_slots = SAVED_SLOT,
    };
    const tit_gaps *gaps = tit_move_gaps(r->finder);
    const uint32_t moved = r->moves.count;
    if (!tit_find_glyphs(r->book, now->pixels, r->saved->pixels, gaps->items, gaps->count, whole(r), &r->moves)) {
        return TITELLUS_NO_MEMORY;
    }
    tit_mask_moves(now->pixels, r->recording.width, r->recording.height, gaps, &r->moves, &r->masked);
    if (is_saved) {
        tit_glyph_book_advance(r->book, &r->moves, moved);
        tit_move_finder_advance(r->finder);
        r->saved = now;
    }
    r->is_shown_kept = !is_saved;
    return code_frame(r, r->masked.pixels, whole(r), 0.0F, &how);
}

/* One frame for each box; all but the last are shown for no time, and so together with it. */
static titellus_status code_placed(titellus_recorder *r, const tit_screen *now, const tit_boxes *boxes) {
    titellus_status status = TITELLUS_OK;
    for (uint32_t i = 0; i < boxes->count && status == TITELLUS_OK; ++i) {
        const tit_reframing how = {
            .showing = {.is_placed = true,
                        .left = boxes->items[i].left,
                        .top = boxes->items[i].top,
                        .below = SHOWN_SLOT,
                        .slot = SHOWN_SLOT},
            .moves = &r->moves,
            .moves_slot = SAVED_SLOT,
            .sheet_slots = SHOWN_SLOT,
        };
        r->moves.count = 0;
        if (!tit_find_glyphs(r->book, now->pixels, r->saved->pixels, &boxes->items[i], 1U, boxes->items[i],
                             &r->moves)) {
            return TITELLUS_NO_MEMORY;
        }
        const uint32_t *pixels = now->pixels;
        if (r->moves.count > 0U) {
            const tit_gaps gap = {.items = {boxes->items[i]}, .count = 1U};
            tit_mask_moves(now->pixels, r->recording.width, r->recording.height, &gap, &r->moves, &r->masked);
            pixels = r->masked.pixels;
        }
        status = code_frame(r, pixels, boxes->items[i], 0.0F, &how);
        if (status == TITELLUS_OK && i + 1U < boxes->count && !tit_put_waiting(&r->out, &r->waiting)) {
            status = TITELLUS_NO_MEMORY;
        }
    }
    return status;
}

/*
 * Adds the differences between a part of the picture and the frame before to that. All but the last of the frames that
 * this takes are shown for no time.
 */
static titellus_status code_sum(titellus_recorder *r, const tit_screen *now, titellus_rectangle part,
                                tit_sum_kind kind) {
    const uint32_t width = r->recording.width;
    const uint32_t height = r->recording.height;
    if (!r->is_shown_kept) { /* it is the saved one then */
        if (!tit_put_shown_again(&r->out, width, height, SAVED_SLOT, SHOWN_SLOT)) {
            return TITELLUS_NO_MEMORY;
        }
        r->is_shown_kept = true;
    }
    if (r->middle_width < part.width || r->middle_height < part.height) {
        r->middle_width = part.width;
        r->middle_height = part.height;
        if (!tit_put_middle_sheet(&r->out, part.width, part.height, MIDDLE_SLOT)) {
            return TITELLUS_NO_MEMORY;
        }
    }
    const tit_reframing how = {
        .showing = {.is_placed = part.width < width || part.height < height,
                    .left = part.left,
                    .top = part.top,
                    .below = SHOWN_SLOT,
                    .slot = SHOWN_SLOT,
                    .is_added = true},
        .has_middle = true,
        .middle_slot = MIDDLE_SLOT,
        .sheet_slots = MIDDLE_SLOT,
    };
    r->masked.is_flat = false;
    titellus_status status = TITELLUS_OK;
    bool is_done = false;
    for (uint32_t round = 0; !is_done && status == TITELLUS_OK; ++round) {
        if (round > 0U && !tit_put_waiting(&r->out, &r->waiting)) {
            return TITELLUS_NO_MEMORY;
        }
        is_done = tit_take_differences(now->pixels, r->shown->pixels, width, part, round, r->masked.pixels);
        const bool is_photo = kind == TIT_SUM_FILMED && round == 0U; /* later rounds are nearly empty */
        status = code_frame(r, r->masked.pixels, part, is_photo ? surely_photo : 0.0F, &how);
        r->sums += 1U;
    }
    r->film = (kind == TIT_SUM_FILMED) ? part : r->film;
    return status;
}

static tit_sum_kind judge_sum(const titellus_recorder *r, const tit_screen *now, titellus_rectangle part) {
    return (r->sums < MOST_SUMS && (uint64_t)part.width * part.height >= MOVE_AREA)
               ? tit_judge_sum(now->pixels, r->shown->pixels, r->recording.width, part)
               : TIT_SUM_WORSE;
}

static bool is_same_box(titellus_rectangle a, titellus_rectangle b) {
    return a.left == b.left && a.top == b.top && a.width == b.width && a.height == b.height;
}

static titellus_status code_change(titellus_recorder *r, const tit_screen *now, const tit_boxes *boxes) {
    const uint64_t all = (uint64_t)r->recording.width * r->recording.height;
    const uint64_t area = tit_boxes_area(boxes);
    if (r->shown == NULL || r->since_full >= r->recording.full_ticks) {
        return code_full(r, now);
    }
    const titellus_rectangle film = r->film;
    r->film = (titellus_rectangle){.width = 0U};
    if (boxes->count == 1U && r->is_shown_kept && is_same_box(film, boxes->items[0]) &&
        judge_sum(r, now, film) == TIT_SUM_FILMED) { /* a film that goes on moves nowhere */
        return code_sum(r, now, film, TIT_SUM_FILMED);
    }
    if (area >= MOVE_AREA || !r->is_shown_kept) {
        if (!tit_find_moves(r->finder, now, r->saved, &r->moves)) {
            return TITELLUS_NO_MEMORY;
        }
        const uint64_t left = tit_move_gaps(r->finder)->area;
        if (r->is_shown_kept ? left < area / 2U : left < all / 4U * 3U) {
            return code_moved(r, now, r->moves.shifted >= area / 8U && r->moves.shifted > 0U);
        }
    }
    const bool is_placed = r->is_shown_kept && area < all / 4U * 3U;
    const titellus_rectangle part = (is_placed || boxes->count == 1U) ? boxes->items[0] : whole(r);
    const tit_sum_kind kind = (!is_placed || boxes->count == 1U) ? judge_sum(r, now, part) : TIT_SUM_WORSE;
    if (kind != TIT_SUM_WORSE) {
        return code_sum(r, now, part, kind);
    }
    return is_placed ? code_placed(r, now, boxes) : code_full(r, now);
}

/* Gives the sink all that is complete. */
static titellus_status drain(titellus_recorder *r) {
    if (r->out.len > 0U && !r->sink.write(r->sink.context, r->out.data, r->out.len)) {
        return TITELLUS_SINK_FAILED;
    }
    r->out.len = 0;
    return TITELLUS_OK;
}

static titellus_status add_frame(titellus_recorder *r, const uint8_t *pixels, size_t stride, uint32_t ticks) {
    const tit_view view = {
        .pixels = pixels,
        .stride = stride,
        .width = r->recording.width,
        .height = r->recording.height,
        .bytes = tit_layout_bytes(r->recording.layout),
    };
    tit_screen *fresh = free_picture(r);
    const tit_screen *now = fresh;
    tit_boxes boxes = {.count = 0};
    tit_take_frame(&view, r->shown, fresh, &r->last_stamp, &boxes);
    if (r->shown != NULL) {
        if (boxes.count == 0U && ticks <= UINT32_MAX - r->waiting.showing.ticks) {
            r->waiting.showing.ticks += ticks;
            r->since_full += ticks;
            return TITELLUS_OK;
        }
        if (boxes.count == 0U) { /* a pixel is written again so that there is a frame to count on */
            boxes = (tit_boxes){.items = {{.width = 1U, .height = 1U}}, .count = 1U};
            now = r->shown;
        }
        if (!tit_put_waiting(&r->out, &r->waiting)) {
            return TITELLUS_NO_MEMORY;
        }
    }
    titellus_status status = drain(r);
    status = (status == TITELLUS_OK) ? code_change(r, now, &boxes) : status;
    r->shown = now;
    r->waiting.showing.ticks = ticks;
    r->since_full += ticks;
    return status;
}

titellus_status titellus_recorder_add(titellus_recorder *r, const uint8_t *pixels, size_t stride, uint32_t ticks) {
    if (r->status != TITELLUS_OK) {
        return r->status;
    }
    if (r->is_finished || ticks == 0U || stride / tit_layout_bytes(r->recording.layout) < r->recording.width) {
        return TITELLUS_BAD_ARGUMENT;
    }
    r->status = add_frame(r, pixels, stride, ticks);
    return r->status;
}

titellus_status titellus_recorder_finish(titellus_recorder *r) {
    if (r->status != TITELLUS_OK) {
        return r->status;
    }
    if (r->is_finished || r->shown == NULL) {
        return TITELLUS_BAD_ARGUMENT;
    }
    r->waiting.showing.is_last = true;
    r->status = tit_put_waiting(&r->out, &r->waiting) ? drain(r) : TITELLUS_NO_MEMORY;
    r->is_finished = true;
    return r->status;
}
