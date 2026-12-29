#ifndef TIT_READ_TOUCH_H
#define TIT_READ_TOUCH_H

#include "read_guard.h"

/*
 * New memory that threads fill by rows. The system clears each of its pages, large ones where it can, when the page is
 * first touched: once for each of the threads that do so at the same time. It takes about as long as filling the page,
 * and several threads clear no more in the same time than one. So one thread touches the pages ahead of the others, by
 * writing a zero to the first row that begins in each, and whoever fills rows asks for them first.
 */
typedef struct tit_touch tit_touch;

typedef enum tit_page_state {
    TIT_PAGE_NEW = 0,
    TIT_PAGE_BUSY, /* a thread is touching it */
    TIT_PAGE_READY,
} tit_page_state;

/* origin is where row 0 begins and step what leads to the next row, which may be negative. Null without memory. */
tit_touch *tit_touch_open(tit_guard *guard, uint8_t *origin, ptrdiff_t step, uint32_t rows);

/* No thread may use it any more. For the functions below null stands for memory without new pages. */
void tit_touch_close(tit_guard *guard, tit_touch *touch);

/* Touches the first page that is new. False when there is none, another thread is here, or after tit_touch_stop. */
bool tit_touch_next(tit_touch *touch);
void tit_touch_stop(tit_touch *touch);

/* The least of the states of the pages that some rows begin in. There has to be one row at least. */
tit_page_state tit_touch_state(tit_touch *touch, uint32_t top, uint32_t bottom);

/* Returns when these pages have been touched, by this thread or another. Nothing may be written to a row before. */
void tit_touch_rows(tit_touch *touch, uint32_t top, uint32_t bottom);

/* The number of the page that a row begins in, which grows with the rows. */
uint32_t tit_touch_page(const tit_touch *touch, uint32_t row);

#endif
