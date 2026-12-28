#ifndef TIT_FRAME_H
#define TIT_FRAME_H

#include "entropy.h"

/*
 * What surrounds the coded pixels in a file: its header and, for each frame, a header and a table of sections. A frame
 * of one group is a single section. A larger one has a section that all groups share, and then one for each group from
 * left to right and top to bottom; tit_frame adds the empty sections that the format wants between them.
 */
enum {
    TIT_MIN_GROUP_DIM = 128,
    TIT_MAX_GROUP_DIM = 1024,
    TIT_MAX_SECTIONS = 65536, /* libjxl opens no frame with more */
};

typedef enum tit_frame_kind {
    TIT_FRAME_PICTURE, /* the last frame, as large as the picture */
    TIT_FRAME_SHEET, /* never shown: patches of later frames are cut from it */
} tit_frame_kind;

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
    bool has_patches; /* the shared section begins with them */
    tit_section shared; /* unused when there is one group */
    const tit_section *groups;
} tit_frame;

uint32_t tit_frame_group_count(const tit_frame *frame);

/* The number that the format gives to a group's stream, which trees can ask for. */
uint32_t tit_frame_stream(const tit_frame *frame, uint32_t group);

/* Appends the signature and the header of the file, after a container where the size of the picture calls for one. */
bool tit_put_file_header(tit_bits *out, uint32_t width, uint32_t height, bool has_alpha);

/* Appends the header and the table of sections of a frame. The sections themselves follow, the shared one first. */
bool tit_put_frame_header(tit_bits *out, const tit_frame *frame);

#endif
