#include "read_bits.h"

tit_in tit_in_fill_slowly(tit_in in) {
    while (in.count <= 56U) {
        if (in.at < in.end) {
            in.bits |= (uint64_t)*in.at << in.count;
            in.at += 1U;
        } else {
            in.zeros += 8U;
        }
        in.count += 8U;
    }
    return in;
}

void tit_in_skip(tit_in *in, uint64_t count) {
    tit_in_fill(in);
    if (count <= in->count) {
        while (count > 0U) {
            const uint32_t step = (count > 32U) ? 32U : (uint32_t)count;
            tit_in_drop(in, step);
            count -= step;
        }
        return;
    }
    count -= in->count;
    const uint64_t left = (uint64_t)(in->end - in->at) * 8U;
    in->bits = 0U;
    in->count = 0U;
    if (count > left) {
        in->at = in->end;
        in->zeros += 1U; /* counts as a read behind the end */
        return;
    }
    in->at += count / 8U;
    tit_in_read(in, (uint32_t)(count % 8U));
}

uint32_t tit_in_read_u32(tit_in *in, const tit_u32 *field) {
    const uint32_t choice = tit_in_read(in, 2U);
    return field->offset[choice] + tit_in_take(in, field->bits[choice]);
}

uint64_t tit_in_read_u64(tit_in *in) {
    switch (tit_in_read(in, 2U)) {
    case 0U:
        return 0U;
    case 1U:
        return 1U + tit_in_take(in, 4U);
    case 2U:
        return 17U + tit_in_take(in, 8U);
    default:
        break;
    }
    uint64_t value = tit_in_take(in, 12U);
    for (uint32_t shift = 12U; tit_in_flag(in); shift += 8U) {
        if (shift == 60U) {
            return value | (uint64_t)tit_in_read(in, 4U) << shift;
        }
        value |= (uint64_t)tit_in_read(in, 8U) << shift;
    }
    return value;
}

void tit_in_skip_halves(tit_in *in, uint32_t count) {
    enum { EXPONENT = 0x7C00 };
    for (uint32_t i = 0; i < count && !tit_in_failed(in); ++i) {
        tit_in_spoil_unless(in, (tit_in_read(in, 16U) & EXPONENT) != EXPONENT);
    }
}
