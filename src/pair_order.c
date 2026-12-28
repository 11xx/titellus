#include "pair_order.h"

const uint8_t tit_pair_slope_limits[TIT_PAIR_LEVELS - 1] = {0U, 2U, 5U, 11U, 31U};
const uint8_t tit_pair_error_limits[TIT_PAIR_LEVELS - 1] = {0U, 1U, 3U, 6U, 13U};

tit_pair_cell tit_pair_cell_of(uint32_t token) {
    enum { WIDTH = 4, HEIGHT = 8 }; /* of the first rectangle */
    if (token < TIT_PAIR_SPLIT) {
        return (tit_pair_cell){
            .first = (int8_t)((int32_t)(token / HEIGHT) - WIDTH / 2),
            .second = (int8_t)((int32_t)(token % HEIGHT) - HEIGHT / 2),
        };
    }
    const uint32_t ring = (token - TIT_PAIR_SPLIT) / TIT_PAIR_RING;
    const uint32_t half = (token - TIT_PAIR_SPLIT) % TIT_PAIR_RING / (TIT_PAIR_RING / 2);
    const int32_t cell = (int32_t)((token - TIT_PAIR_SPLIT) % (TIT_PAIR_RING / 2));
    const bool is_wider = ring % 2U == 0U; /* rather than higher */
    const int32_t width = WIDTH << ((ring + 1U) / 2U); /* of the rectangle that the ring lies around */
    const int32_t height = HEIGHT << (ring / 2U);
    tit_pair_cell c = {.first_bits = (uint8_t)((ring + 1U) / 2U), .bits = (uint8_t)(ring + 1U)};
    if (is_wider) {
        c.first = (int8_t)(((half == 0U) ? -width : width / 2) + cell / 4 * (width / 4));
        c.second = (int8_t)(-height / 2 + cell % 4 * (height / 4));
    } else {
        c.first = (int8_t)(-width / 2 + cell / 2 * (width / 4));
        c.second = (int8_t)(((half == 0U) ? -height : height / 2) + cell % 2 * (height / 4));
    }
    return c;
}

void tit_pair_list(int16_t first[TIT_PAIRS], int16_t second[TIT_PAIRS]) {
    uint32_t at = 0;
    for (uint32_t token = 0; token < TIT_PAIR_CELLS; ++token) {
        const tit_pair_cell c = tit_pair_cell_of(token);
        for (uint32_t i = 0; i < 1U << c.bits; ++i) {
            first[at] = (int16_t)(c.first + (int32_t)(i & ((1U << c.first_bits) - 1U)));
            second[at] = (int16_t)(c.second + (int32_t)(i >> c.first_bits));
            at += 1U;
        }
    }
}
