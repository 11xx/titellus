#include "record_list.h"

#include "patches.h"
#include "pool.h"

bool tit_put_listed(tit_bits *out, const tit_listed_box *boxes, uint32_t count, const tit_listed_place *places) {
    tit_pool *pool = tit_pool_open(1U, 1U, NULL); /* also the memory for what follows */
    if (pool == NULL) {
        return false;
    }
    uint32_t place_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        place_count += boxes[i].count;
    }
    tit_patch *patches = tit_new((count + 1U) * sizeof *patches);
    tit_spot *spots = tit_new((place_count + 1U) * sizeof *spots);
    tit_bits bits = {0};
    bool ok = patches != NULL && spots != NULL;
    for (uint32_t i = 0; ok && i < count; ++i) {
        const tit_listed_box *b = &boxes[i];
        patches[i] = (tit_patch){
            .slot = b->slot,
            .x = b->x,
            .y = b->y,
            .width = b->width,
            .height = b->height,
            .first = b->first,
            .count = b->count,
            .replaces = b->replaces,
        };
    }
    for (uint32_t i = 0; ok && i < place_count; ++i) {
        spots[i] = (tit_spot){.x = places[i].x, .y = places[i].y};
    }
    ok = ok && tit_put_patches(&bits, pool, patches, count, spots, TIT_PATCH_NO_ALPHA);
    /* The output outlives the pool, and so must not grow from its memory. */
    tit_heap_worker *former = tit_heap_enter(NULL, 0U);
    ok = ok && tit_put_bits(out, &bits);
    tit_heap_leave(former);
    tit_pool_close(pool);
    return ok;
}
