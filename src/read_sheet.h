#ifndef TIT_READ_SHEET_H
#define TIT_READ_SHEET_H

#include "read_frame.h"
#include "read_lanes.h"
#include "read_numbers.h"

/*
 * Earlier frames that patches are taken from, for the short way: their samples stand in the order of the caller's
 * bytes. Each has 16 bits, and they are split: a row of all low bytes comes first, and one of the high bytes behind it.
 * So a letter is added by adding bytes, and the high ones only tell whether that was right. A place without a sample
 * holds 0.
 */
enum {
    TIT_INK_SPARE = 32, /* bytes behind the last row that may be read */
};

/* Bytes from the low ones of a row to its high ones, and from there to the next row. */
static inline size_t tit_ink_stride(const tit_read_frame *sheet) {
    return (size_t)sheet->header.width * sheet->ink_bytes;
}

/* The low bytes of a pixel. */
static inline uint8_t *tit_ink_at(const tit_read_frame *sheet, uint32_t left, uint32_t top) {
    return sheet->ink + (size_t)2U * top * tit_ink_stride(sheet) + (size_t)left * sheet->ink_bytes;
}

/* Memory that tit_sheet_reserve needs for a sheet that has none, for so many samples a pixel. Null without memory. */
uint8_t *tit_sheet_room(const tit_frame_context *context, const tit_frame_header *header, uint32_t bytes);

/*
 * Makes room for the samples of a frame without patches, or keeps what is there when it is of the same kind. planes
 * says what stands in each of the first bytes of a pixel.
 */
titellus_status tit_sheet_reserve(const tit_frame_context *context, const int32_t *planes, uint32_t bytes,
                                  tit_read_frame *sheet);

/*
 * Reads up to TIT_MOST_LANES groups of a frame that was reserved, but more than one only if it has a lane plan. Several
 * threads may do so at once with different groups. Those with samples that need more bits are marked.
 */
titellus_status tit_sheet_read(const tit_frame_context *context, tit_read_frame *sheet, const uint32_t *groups,
                               uint32_t count);

/* Brings groups that lanes have read to the sheet, and reads those that are not done the general way. */
titellus_status tit_sheet_store(const tit_frame_context *context, tit_read_frame *sheet, tit_lane_batch *batch);

/* For groups of palette numbers that are read in turns: where they go, what colours become, and what is done last. */
void tit_sheet_aim(const tit_read_frame *sheet, const uint32_t *groups, uint32_t count, tit_number_target *targets);
tit_tint_kind tit_sheet_tint_kind(const tit_read_frame *sheet);
titellus_status tit_sheet_finish(const tit_frame_context *context, tit_read_frame *sheet, const uint32_t *groups,
                                 uint32_t count, const bool *done);

/* For such groups that are read one by one: makes what numbers stand for. By one thread, and before all others. */
titellus_status tit_sheet_mix(const tit_frame_context *context, tit_read_frame *sheet);

/* Whether all groups that an area touches could be made ready. */
bool tit_sheet_has(const tit_read_frame *sheet, uint32_t left, uint32_t top, uint32_t width, uint32_t height);

#endif
