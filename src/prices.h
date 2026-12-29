#ifndef TIT_PRICES_H
#define TIT_PRICES_H

#include <stdint.h>

enum {
    TIT_CELLS_LOADED = 7, /* at most, behind a row that is priced; so many have to be there */
};

/* What the cells of a row take as changes from their neighbours, in sixteenths of a bit. */
typedef struct tit_row_price {
    uint32_t sum; /* of tit_price_change */
    uint32_t evens; /* cells like the one to the left, the one above and the one between these */
} tit_row_price;

/* left and up_left are the cells before both rows. Where above is null, zeros are above the row. */
tit_row_price tit_price_row(const uint32_t *row, const uint32_t *above, uint32_t width, uint32_t left,
                            uint32_t up_left);

#endif
