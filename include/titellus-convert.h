#ifndef TITELLUS_CONVERT_H
#define TITELLUS_CONVERT_H

#include "titellus.h"

/*
 * Gives a JPEG XL file to programs that may not know the format, such as the target of a drag or the reader of a
 * clipboard. It is a library beside titellus, which it needs in the same version, and follows the same rules: see
 * titellus.h. Other options than threads, cancelling and memory do not exist here.
 */
#ifdef __cplusplus
extern "C" {
#endif

/* The MIME types that a file can be given as, ended by null and best first: the file itself, then image/png. */
extern const char *const titellus_convert_types[];

/*
 * Gives a file to a sink as one of these types. The file itself passes as it is, unread. Pixels are the same in PNG,
 * and an alpha stays. What the sink got is only of use when the call succeeds: a damaged file may show late that it is.
 * A type that is not in the list is a TITELLUS_BAD_ARGUMENT. A file with more than 8 bits a channel, with other colours
 * than sRGB or with alpha multiplied in is TITELLUS_UNSUPPORTED as PNG, since the PNG would lose that.
 */
titellus_status titellus_convert(const uint8_t *file, size_t size, const char *type, const titellus_options *options,
                                 const titellus_sink *sink);

/*
 * Writes a PNG in little time rather than in few bytes, with the memory of some rows for each thread, however long the
 * picture is. Layouts are those of RGB with 8 bits, and one with alpha gives a PNG with alpha. Colours other than sRGB
 * or multiplied by alpha are TITELLUS_UNSUPPORTED. Rows are read once, from top to bottom, and the sink is called by
 * one thread at a time.
 */
titellus_status titellus_write_png(const titellus_rows *rows, const titellus_options *options,
                                   const titellus_sink *sink);

#ifdef __cplusplus
}
#endif

#endif
