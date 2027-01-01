#ifndef TIJ_RECIPE_H
#define TIJ_RECIPE_H

#include "entropy.h"
#include "jpeg_data.h"

/*
 * The box "jbrd" of ISO/IEC 18181-2: what a JPEG file says beside its coefficients, its tables of quantisation, its
 * size, its sampling factors, and the colour profile, Exif and XMP that have places of their own.
 */

/* Whether the box has room for everything that the file has more of than most. Only what fits may be written. */
bool tij_recipe_fits(const tij_jpeg *jpeg);

/* Appends the content of the box. False when memory runs out. */
bool tij_recipe_write(const tij_jpeg *jpeg, tit_bits *out);

/* What a recipe that was read lends its bytes from. */
typedef struct tij_recipe_store {
    uint8_t *plain; /* the segments that it brings itself */
    uint8_t *places; /* room for the others, with their fronts filled in */
} tij_recipe_store;

/*
 * Fills in what the box tells. Segments with a place of their own are zero behind their fronts. Closing both is up to
 * the caller, also after a failure.
 */
titellus_status tij_recipe_read(tit_guard *guard, const uint8_t *data, size_t size, tij_jpeg *jpeg,
                                tij_recipe_store *store);
void tij_recipe_store_close(tit_guard *guard, tij_recipe_store *store);

/* Puts a profile, Exif or XMP into the segments that wait for it. False when it does not fit them exactly. */
bool tij_recipe_place(const tij_jpeg *jpeg, tij_recipe_store *store, tij_app_kind kind, const uint8_t *data,
                      size_t size);

/* The bytes of a segment in front of what has a place of its own: from the second byte of the marker on. */
enum {
    TIJ_PROFILE_FRONT = 17,
    TIJ_EXIF_FRONT = 9,
    TIJ_XMP_FRONT = 32,
};

/* What follows the size in such a segment. */
extern const uint8_t tij_profile_name[12];
extern const uint8_t tij_exif_name[6];
extern const uint8_t tij_xmp_name[29];

#endif
