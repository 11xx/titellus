#ifndef TIT_FRAME_H
#define TIT_FRAME_H

#include "entropy.h"
#include "format.h"
#include "pool.h"

/*
 * What surrounds the coded pixels in a file: its header and, for each frame, a header and a table of sections. A frame
 * of one group is a single section. A larger one has a section that all groups share, and then one for each group from
 * left to right and top to bottom; tit_frame adds the empty sections that the format wants between them.
 */
enum {
    TIT_MIN_GROUP_DIM = 128,
    TIT_MAX_GROUP_DIM = 1024,
    TIT_MAX_SECTIONS = 65536, /* libjxl opens no frame with more */
    TIT_ALPHA_SLOT = 3, /* the one that no sheet is kept in, but the alpha of a page, or a picture that goes on */
};

typedef enum tit_frame_kind {
    TIT_FRAME_PICTURE, /* the last frame, as large as the picture */
    TIT_FRAME_ON_ALPHA, /* the same, but added to a black one before it that has the alpha */
    TIT_FRAME_ALPHA, /* that frame, as large as the picture */
    TIT_FRAME_SHEET, /* never shown: patches of later frames are cut from it */
} tit_frame_kind;

/* What the header of a shown frame of a recording says beside that of a still picture. */
typedef struct tit_showing {
    uint32_t ticks;
    bool is_last;
    bool is_placed; /* it covers only a part of the picture, and lies on the one that is kept in below */
    uint32_t left;
    uint32_t top;
    uint32_t below;
    uint32_t slot; /* where the picture is kept with it, unless it is the last one */
    bool keeps_itself; /* so that patches can be cut from it; only for one that is not placed */
    bool is_added; /* to the picture that is kept in below, instead of replacing it */
} tit_showing;

/* What a recording says about all of its frames. */
typedef struct tit_recording_header {
    uint32_t width;
    uint32_t height;
    uint32_t ticks_per_second; /* at most 1 << 30 */
    uint32_t loops; /* 0 for no end */
} tit_recording_header;

typedef struct tit_section {
    const uint8_t *data;
    size_t size;
} tit_section;

typedef struct tit_frame {
    tit_frame_kind kind;
    uint32_t width;
    uint32_t height;
    uint32_t group_dim; /* a power of two from TIT_MIN_GROUP_DIM to TIT_MAX_GROUP_DIM */
    uint32_t slot; /* of a sheet: the number from 0 to 3 that patches know it by */
    bool has_alpha;
    bool is_grey;
    bool has_patches; /* the shared section begins with them */
    bool is_part; /* of the picture, over all its width: it is put on what the frames before it have shown */
    bool goes_on; /* another part follows, for which the picture is kept so far */
    uint32_t top; /* of a part, in the picture */
    tit_section shared; /* unused when there is one group */
    const tit_section *groups;
    const tit_showing *showing; /* or null outside of recordings */
} tit_frame;

static inline uint32_t tit_frame_channels(const tit_frame *frame) {
    return (frame->is_grey ? 1U : 3U) + (frame->has_alpha ? 1U : 0U);
}

uint32_t tit_frame_group_count(const tit_frame *frame);

/* The entries that the table of a frame has. */
uint64_t tit_section_count(uint32_t width, uint32_t height, uint32_t group_dim);

/* The number that the format gives to a group's stream, which trees can ask for. */
uint32_t tit_frame_stream(const tit_frame *frame, uint32_t group);

/* The parts of a file in their order. They stay where they are, so their memory has to last until the file is made. */
typedef struct tit_file {
    tit_section *parts;
    size_t capacity;
    uint32_t count;
    bool is_wide; /* some places in palettes need more than 16 bits with their sign */
    bool is_refused; /* a frame has more sections or a larger tree than readers take */
    uint32_t longest_side; /* of its frames */
    uint64_t pixels; /* of all its frames */
} tit_file;

/* Adds the parts of one file behind those of another. */
bool tit_add_parts(tit_file *file, const tit_section *parts, uint32_t count);

/*
 * Appends the signature and the header of a file with these frames, after a container where they are too much for a
 * plain one.
 */
bool tit_put_file_header(tit_bits *out, tit_pool *pool, uint32_t width, uint32_t height, const tit_format *format,
                         const tit_file *frames);

/* The same for a recording, always in a container, which more frames than a plain file may have need. */
bool tit_put_recording_header(tit_bits *out, const tit_recording_header *header);

/* Appends what stands before the table of sections. */
bool tit_put_frame_fields(tit_bits *out, const tit_frame *frame);

/* Appends what stands before the sections of a frame, which follow it, the shared one first. */
bool tit_put_frame_header(tit_bits *out, const tit_frame *frame);

/* Lets a file know of a frame that comes later, for its header. */
void tit_count_frame(tit_file *file, uint32_t width, uint32_t height);

/* Adds a frame with all its sections. */
bool tit_add_frame(tit_file *file, const tit_frame *frame);

/* Adds what an output holds. */
bool tit_add_bits(tit_file *file, const tit_bits *bits);

/* The bytes of all parts. */
size_t tit_file_size(const tit_file *file);

/*
 * Copies all parts into one piece of memory, which belongs to malloc. Null when memory runs out. The pool's last run.
 */
uint8_t *tit_join_file(tit_pool *pool, const tit_file *file, size_t *size);

#endif
