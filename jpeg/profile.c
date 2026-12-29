#include "profile.h"

#include <string.h>

void tij_profile_guess(uint8_t header[TIJ_PROFILE_HEADER], size_t size) {
    static const uint8_t numbers[12] = {0, 0, 246, 214, 0, 1, 0, 0, 0, 0, 211, 45};
    memset(header, 0, TIJ_PROFILE_HEADER);
    for (uint32_t i = 0; i < 4U; ++i) {
        header[i] = (uint8_t)(size >> (24U - 8U * i));
    }
    header[8] = 4;
    memcpy(header + 12, "mntrRGB XYZ ", 12);
    memcpy(header + 36, "acsp", 4);
    memcpy(header + 68, numbers, sizeof numbers);
}

void tij_profile_correct(uint8_t header[TIJ_PROFILE_HEADER], const uint8_t *profile, size_t at) {
    if (at == 8U) {
        memcpy(header + 80, profile + 4, 4); /* who made it is often the one whose engine it prefers */
    } else if (at == 41U) {
        if (profile[40] == 'A') {
            memcpy(header + 41, "PPL", 3);
        } else if (profile[40] == 'M') {
            memcpy(header + 41, "SFT", 3);
        }
    } else if (at == 42U) {
        if (profile[40] == 'S' && profile[41] == 'G') {
            memcpy(header + 42, "I ", 2);
        } else if (profile[40] == 'S' && profile[41] == 'U') {
            memcpy(header + 42, "NW", 2);
        }
    }
}

static uint32_t is_letter(uint32_t byte) {
    return (uint32_t)((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z'));
}

static uint32_t is_digit(uint32_t byte) {
    return (uint32_t)((byte >= '0' && byte <= '9') || byte == '.' || byte == ',');
}

static uint32_t kind_of_last(uint32_t byte) {
    if (is_letter(byte) != 0U) {
        return 0U;
    }
    if (is_digit(byte) != 0U) {
        return 1U;
    }
    if (byte < 16U) {
        return (byte < 2U) ? 2U + byte : 4U;
    }
    return (byte == 255U) ? 6U : (byte > 240U) ? 5U : 7U;
}

static uint32_t kind_of_former(uint32_t byte) {
    if (is_letter(byte) != 0U) {
        return 0U;
    }
    if (is_digit(byte) != 0U) {
        return 1U;
    }
    return (byte < 16U) ? 2U : (byte > 240U) ? 3U : 4U;
}

uint32_t tij_profile_context(size_t at, uint32_t last, uint32_t former) {
    return (at > TIJ_PROFILE_HEADER) ? 1U + kind_of_last(last) + 8U * kind_of_former(former) : 0U;
}
