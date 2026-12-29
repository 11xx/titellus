#ifndef TIT_STORE_H
#define TIT_STORE_H

#include "memory.h"
#include "titellus.h"

/* The heap of a store, with room for as many threads as a pool can have. */
tit_heap *tit_store_heap(titellus_store *store);

#endif
