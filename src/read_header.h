#ifndef TIT_READ_HEADER_H
#define TIT_READ_HEADER_H

#include "read_bits.h"
#include "read_guard.h"

/*
 * What stands in front of the samples: the header of the picture, and for each frame a header and a table of sections.
 * Everything is parsed, also what this library cannot draw, so that such a file is not taken for a broken one.
 */
enum {
    TIT_MAX_EXTRAS = 256,
    TIT_SLOTS = 4, /* where frames are kept for later ones */
    TIT_NO_ALPHA = -1,
    TIT_QUANT_TABLES = 17,
    TIT_LOW_GROUPS = 8, /* groups along the side of a group of the lowest frequencies */
    TIT_MOST_DEPTH = 16,
};

typedef struct tit_picture_header {
    uint32_t width; /* before the picture is turned */
    uint32_t height;
    uint32_t orientation; /* 1 to 8, as Exif numbers them */
    uint32_t depth; /* bits of a sample */
    uint32_t colours; /* planes of colour: 1 or 3 */
    uint32_t extras; /* planes behind them */
    int32_t alpha; /* the first of these that is an alpha, or TIT_NO_ALPHA */
    uint8_t extra_depths[TIT_MAX_EXTRAS];
    bool extra_is_multiplied[TIT_MAX_EXTRAS]; /* an alpha, by which others have been multiplied */
    bool has_animation; /* which titellus_read refuses, whatever supported says */
    uint32_t ticks; /* of an animation, in so many seconds */
    uint32_t seconds;
    uint32_t loops;
    bool has_timecodes;
    bool is_xyb;
    bool is_wide; /* some planes need more than 16 bits */
    bool has_preview;
    uint32_t preview_width;
    uint32_t preview_height;
    bool has_profile; /* which stands behind the header */
    bool is_srgb; /* so the header says; else the samples are exact all the same */
    uint8_t primaries; /* numbers of H.273, or TIT_UNKNOWN_COLOUR */
    uint8_t transfer;
    bool is_multiplied; /* the colours by the alpha */
    bool supported; /* as far as this header tells */
} tit_picture_header;

/* How samples are put on what is there. The first five are those of whole frames too. */
typedef enum tit_blend_mode {
    TIT_BLEND_REPLACE = 0,
    TIT_BLEND_ADD,
    TIT_BLEND_OVER,
    TIT_BLEND_ADD_OVER, /* added in proportion to alpha */
    TIT_BLEND_MULTIPLY,
    TIT_BLEND_KEEP,
    TIT_BLEND_UNDER,
    TIT_BLEND_ADD_UNDER,
} tit_blend_mode;

typedef struct tit_blend {
    uint8_t mode; /* a tit_blend_mode */
    uint8_t alpha; /* the plane behind the colours that holds it */
    bool clamps; /* alpha, or a factor, to what a sample can show */
    uint8_t source; /* the slot of what is there; of frames only */
} tit_blend;

typedef enum tit_frame_type {
    TIT_FRAME_REGULAR = 0,
    TIT_FRAME_LOW_FREQUENCY,
    TIT_FRAME_REFERENCE,
    TIT_FRAME_SKIPPED_PROGRESS,
} tit_frame_type;

typedef struct tit_frame_section {
    uint64_t at; /* in the codestream */
    uint32_t size;
} tit_frame_section;

typedef struct tit_frame_header {
    tit_frame_type type;
    bool modular;
    bool has_patches;
    bool supported;
    uint32_t group_dim;
    uint32_t passes;
    int8_t least_shift[11]; /* of the planes that come with each pass */
    int32_t left; /* where the frame lies on the picture */
    int32_t top;
    uint32_t width;
    uint32_t height;
    bool is_placed; /* it says where it lies and how large it is */
    bool covers; /* the whole picture */
    uint32_t ticks; /* that it is shown for */
    bool is_last;
    bool is_kept; /* in a slot */
    bool keeps_itself; /* and not the picture after blending */
    uint32_t slot;
    tit_blend *blends; /* of the colours, and then of each plane behind them; null for a frame that is never shown */
    uint32_t columns; /* of groups */
    uint32_t rows;
    uint32_t low_columns; /* of groups of the lowest frequencies */
    uint32_t low_rows;
    uint32_t section_count;
    tit_frame_section *sections;
} tit_frame_header;

/* Leaves the reader where the first frame starts, or a profile in front of it. */
titellus_status tit_picture_header_read(tit_in *in, tit_picture_header *header);

/* Reads the frame that starts at this byte, and gives the byte where the next one does. */
titellus_status tit_frame_header_read(tit_guard *guard, const tit_picture_header *picture, const uint8_t *data,
                                      size_t size, uint64_t *at, bool is_preview, tit_frame_header *frame);
void tit_frame_header_close(tit_guard *guard, tit_frame_header *frame);

static inline uint32_t tit_divide_up(uint32_t v, uint32_t by) {
    return v / by + ((v % by != 0U) ? 1U : 0U);
}

static inline uint32_t tit_frame_groups(const tit_frame_header *f) {
    return f->columns * f->rows;
}

static inline uint32_t tit_frame_low_groups(const tit_frame_header *f) {
    return f->low_columns * f->low_rows;
}

/* All that a frame holds stands in one section. */
static inline bool tit_frame_is_single(const tit_frame_header *f) {
    return f->section_count == 1U;
}

#endif
