#ifndef TIT_MAKE_JPEG_H
#define TIT_MAKE_JPEG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* How the coefficients are shared out over the scans of a JPEG file. */
typedef enum made_scans {
    MADE_ONE_SCAN,
    MADE_SCAN_FOR_EACH, /* component */
    MADE_PROGRESSIVE, /* in many scans, of which some only bring lower bits */
    MADE_SCAN_KINDS,
} made_scans;

typedef struct jpeg_plan {
    uint32_t width;
    uint32_t height;
    uint32_t components; /* 1 or 3 */
    uint32_t across; /* sampling factors of the first one */
    uint32_t down;
    uint32_t other_across; /* of the others, at most those; 0 is 1 */
    uint32_t other_down;
    made_scans scans;
    uint32_t interval; /* MCUs between restarts, or 0 */
    uint32_t detail; /* how much is in the blocks: 0 for nothing but DC, up to 8 */
    bool is_rgb;
    bool shares_quants; /* one table for all components */
    bool has_wide_quants; /* with two bytes for each number */
    bool has_idle_runs; /* zeros that are told though nothing follows them */
    bool has_early_ends; /* runs of empty blocks that stop before they have to */
    bool has_odd_padding; /* bits of any kind before markers */
    bool has_notes; /* Exif, XMP, a colour profile, comments and unknown segments */
    bool has_odd_bytes; /* between markers and behind the end */
} jpeg_plan;

/* Makes a JPEG file with random coefficients, without any code of the library. The same seed makes the same file. */
uint8_t *make_jpeg(const jpeg_plan *plan, uint32_t seed, size_t *size);

#endif
