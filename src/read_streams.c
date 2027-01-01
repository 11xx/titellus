#include "read_streams.h"

#if TIT_VECTORS

enum {
    PADDING = 16, /* zeros behind each stream */
    VALUE_BITS = 15,
};

/* A symbol as one word: frequency less one, number of raw bits, and what these are added to. */
static bool pack_symbol(const tit_codes *codes, uint32_t code, uint32_t token, uint32_t freq, bool copies,
                        uint32_t *packed) {
    const tit_uint_config config = codes->configs[code];
    const uint32_t split = 1U << config.split;
    uint32_t raw = 0;
    uint32_t value = token;
    if (freq == 0U) {
        return false;
    }
    if (codes->copies && token >= codes->first_length) {
        *packed = (freq - 1U) | (TIT_LANE_COPY | token) << (TIT_LANE_FREQ_BITS + TIT_LANE_RAW_BITS);
        return copies;
    }
    if (token >= split) {
        const uint32_t kept = (uint32_t)config.msb + config.lsb;
        raw = config.split - kept + ((token - split) >> kept);
        if (raw >= 1U << TIT_LANE_RAW_BITS) {
            return false;
        }
        const uint32_t top = 1U << config.msb | ((token >> config.lsb) & ((1U << config.msb) - 1U));
        value = top << raw << config.lsb | (token & ((1U << config.lsb) - 1U));
    }
    if (value >> VALUE_BITS != 0U) {
        return false;
    }
    *packed = (freq - 1U) | raw << TIT_LANE_FREQ_BITS | value << (TIT_LANE_FREQ_BITS + TIT_LANE_RAW_BITS);
    return true;
}

bool tit_lane_pack_code(const tit_codes *codes, uint32_t code, bool copies, tit_lane_slot *slots) {
    const uint32_t alphabet = 1U << codes->log_alphabet;
    uint32_t last = UINT32_MAX; /* the other symbol of a slot, which often stays the same, and its word */
    uint32_t packed = 0;
    for (uint32_t s = 0; s < alphabet; ++s) {
        const size_t at = ((size_t)code << codes->log_alphabet) + s;
        const tit_ans_slot from = codes->slots[at];
        tit_lane_slot *to = &slots[at];
        to->own_size = from.own;
        to->other_first = from.other_first;
        if (from.own > 0U && !pack_symbol(codes, code, s, from.own_freq, copies, &to->own)) {
            return false;
        }
        if (from.own == TIT_ANS_SCALE >> codes->log_alphabet) {
            continue;
        }
        if (from.other != last && !pack_symbol(codes, code, from.other, from.other_freq, copies, &packed)) {
            return false;
        }
        last = from.other;
        to->other = packed;
    }
    return true;
}

bool tit_lane_stream_from(const tit_in *in, uint32_t state, const uint8_t *start, size_t size, tit_lane_stream *s) {
    if (tit_in_failed(in)) {
        return false;
    }
    const uint64_t place = (uint64_t)(in->at - start) * 8U - (in->count - in->zeros);
    s->state = state;
    s->data = start + place / 8U;
    s->size = size - (size_t)(place / 8U);
    s->skip = (uint32_t)(place % 8U);
    return true;
}

bool tit_lane_streams_join(tit_guard *guard, const tit_lane_stream *streams, tit_lane_source *source,
                           tit_lane_state *state) {
    size_t total = 0;
    for (uint32_t i = 0; i < TIT_LANES; ++i) {
        total += streams[i].size + PADDING;
    }
    if (total > INT32_MAX / 8) {
        return false;
    }
    uint8_t *data = tit_guard_alloc_briefly(guard, total, 1U);
    uint32_t states[TIT_LANES];
    uint32_t stops[TIT_LANES];
    uint32_t places[TIT_LANES];
    uint32_t at = 0;
    for (uint32_t i = 0; data != NULL && i < TIT_LANES; ++i) {
        const uint32_t size = (uint32_t)streams[i].size;
        if (size > 0U) {
            memcpy(data + at, streams[i].data, size);
        }
        memset(data + at + size, 0, PADDING);
        places[i] = at * 8U + streams[i].skip;
        source->ends[i] = (at + size) * 8U;
        stops[i] = at + size + 4U;
        states[i] = streams[i].state;
        at += size + PADDING;
    }
    if (data == NULL) {
        return false;
    }
    source->data = data;
    memcpy(&source->stops, stops, sizeof stops);
    memcpy(&state->places, places, sizeof places);
    memcpy(&state->states, states, sizeof states);
    memset(&state->outside, 0, sizeof state->outside);
    return true;
}

#endif
