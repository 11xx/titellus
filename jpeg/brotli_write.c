#include "brotli_write.h"

enum {
    MOST_PLAIN = 1 << 16, /* bytes in one block that is stored as it is */
    SMALL_FRONT = 16,
};

bool tij_brotli_write(const uint8_t *data, size_t size, tit_bits *out) {
    if (!tit_bits_reserve(out, SMALL_FRONT)) {
        return false;
    }
    tit_put(out, 0U, 1U); /* a window of 64 KiB */
    for (size_t at = 0; at < size;) {
        const size_t length = (size - at < MOST_PLAIN) ? size - at : MOST_PLAIN;
        if (!tit_bits_reserve(out, length + SMALL_FRONT)) {
            return false;
        }
        tit_put(out, 0U, 3U); /* not the last block; its size has 16 bits */
        tit_put(out, length - 1U, 16U);
        tit_put(out, 1U, 1U); /* stored */
        tit_align(out);
        memcpy(out->data + out->len, data + at, length);
        out->len += length;
        at += length;
    }
    if (!tit_bits_reserve(out, SMALL_FRONT)) {
        return false;
    }
    tit_put(out, 3U, 2U); /* the last block, which is empty */
    tit_align(out);
    return true;
}
