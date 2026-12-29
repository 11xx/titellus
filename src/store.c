#include "store.h"

#include <stdlib.h>

#include "pool.h"

struct titellus_store {
    tit_heap *heap;
};

titellus_status titellus_store_open(titellus_store **store) {
    titellus_store *s = malloc(sizeof *s);
    if (s == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    s->heap = tit_heap_open(TIT_MAX_THREADS, TIT_HEAP_UNLIMITED);
    if (s->heap == NULL) {
        free(s);
        return TITELLUS_NO_MEMORY;
    }
    *store = s;
    return TITELLUS_OK;
}

void titellus_store_close(titellus_store *store) {
    if (store != NULL) {
        tit_heap_close(store->heap);
        free(store);
    }
}

tit_heap *tit_store_heap(titellus_store *store) {
    return store->heap;
}
