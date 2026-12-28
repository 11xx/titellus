#include "read_profile.h"

#include "read_codes.h"

enum {
    CONTEXTS = 41,
    HEADER_SIZE = 128, /* its bytes, and the one behind them, share a context */
    MOST_SIZE = 1 << 28,
};

static bool is_letter(uint32_t byte) {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
}

static bool is_digit(uint32_t byte) {
    return (byte >= '0' && byte <= '9') || byte == '.' || byte == ',';
}

/* What the last byte says about the next one, */
static uint32_t kind_of_last(uint32_t byte) {
    if (is_letter(byte)) {
        return 0U;
    }
    if (is_digit(byte)) {
        return 1U;
    }
    if (byte < 16U) {
        return (byte < 2U) ? 2U + byte : 4U;
    }
    return (byte == 255U) ? 6U : (byte > 240U) ? 5U : 7U;
}

/* and the one before that. */
static uint32_t kind_of_second_last(uint32_t byte) {
    if (is_letter(byte)) {
        return 0U;
    }
    if (is_digit(byte)) {
        return 1U;
    }
    return (byte < 16U) ? 2U : (byte > 240U) ? 3U : 4U;
}

/* The two numbers that a profile starts with: how long it is, and how many of its bytes are commands. */
typedef struct profile_front {
    uint64_t value;
    uint32_t bits;
    uint32_t numbers; /* that are complete */
    uint64_t left; /* bytes behind them */
} profile_front;

/* Takes a byte, behind which so many follow. False when a number has too many. */
static bool take_front(profile_front *f, uint32_t byte, uint64_t left) {
    if (f->bits > 56U) {
        return false;
    }
    f->value = ((f->bits == 0U) ? 0U : f->value) | (uint64_t)(byte & 127U) << f->bits;
    f->bits += 7U;
    if (byte < 128U) {
        f->numbers += 1U;
        f->bits = 0U;
        f->left = left;
    }
    return true;
}

static titellus_status read_bytes(tit_guard *guard, tit_in *in, const tit_codes *codes, uint64_t size) {
    tit_symbols symbols;
    titellus_status status = tit_symbols_open(guard, codes, in, 0U, size, false, &symbols);
    uint32_t last = 0;
    uint32_t second_last = 0;
    profile_front front = {0};
    for (uint64_t i = 0; i < size && status == TITELLUS_OK; ++i) {
        const uint32_t context =
            (i > HEADER_SIZE) ? 1U + kind_of_last(last) + 8U * kind_of_second_last(second_last) : 0U;
        second_last = last;
        last = tit_symbols_read(&symbols, context, in);
        if (last > UINT8_MAX || tit_in_failed(in)) {
            status = tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
        } else if (front.numbers < 2U && !take_front(&front, last, size - i - 1U)) {
            status = TITELLUS_DAMAGED;
        }
    }
    if (status == TITELLUS_OK && (!tit_symbols_ended(&symbols) || front.numbers < 2U || front.value > front.left)) {
        status = TITELLUS_DAMAGED;
    }
    tit_symbols_close(guard, &symbols);
    return status;
}

titellus_status tit_profile_skip(tit_guard *guard, tit_in *in) {
    const uint64_t size = tit_in_read_u64(in);
    if (tit_in_failed(in)) {
        return tit_in_fault(in);
    }
    if (size == 0U || size > MOST_SIZE) {
        return TITELLUS_DAMAGED;
    }
    if (!tit_guard_spend(guard, size)) {
        return tit_guard_status(guard);
    }
    tit_codes codes;
    titellus_status status = tit_codes_read(guard, in, CONTEXTS, &codes);
    if (status == TITELLUS_OK) {
        status = read_bytes(guard, in, &codes, size);
        tit_codes_close(guard, &codes);
    }
    if (status == TITELLUS_DAMAGED && tit_in_failed(in)) {
        status = tit_in_fault(in); /* zeros behind the end look like faults */
    }
    return status;
}
