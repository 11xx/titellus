#include "format.h"

#include "profile.h"

enum {
    FORMAT_BYTES = 128,
    SPACE_GREY = 1,
    CHOICE_CUSTOM = 2,
    WHITE_D65 = 1,
    WHITE_DCI = 11,
    PRIMARIES_P3 = 11,
    CURVE_709 = 1,
    INTENT_RELATIVE = 1,
    CURVE_PQ = 16,
    CURVE_HLG = 18,
    PQ_BRIGHTNESS = 0x70E2, /* 10,000 and 1,000 candela for each square metre, as numbers of 16 bits with a fraction */
    HLG_BRIGHTNESS = 0x63D0,
    NEAR = 200, /* millionths that points may lie apart, as they are often rounded */
};

typedef struct colour_space {
    uint8_t number; /* of its primaries in H.273 */
    uint8_t white_choice; /* the format's own numbers, or CHOICE_CUSTOM */
    uint8_t choice;
    tit_point white;
    tit_point rgb[3];
} colour_space;

#define POINT(X, Y) {.x = (X), .y = (Y)}
#define D65 POINT(312700, 329000)
#define ILLUMINANT_C POINT(310000, 316000)

/* The first one that fits counts when a header is read. */
static const colour_space spaces[] = {
    {1U, WHITE_D65, 1U, D65, {POINT(640000, 330000), POINT(300000, 600000), POINT(150000, 60000)}},
    {4U,
     CHOICE_CUSTOM,
     CHOICE_CUSTOM,
     ILLUMINANT_C,
     {POINT(670000, 330000), POINT(210000, 710000), POINT(140000, 80000)}},
    {5U, WHITE_D65, CHOICE_CUSTOM, D65, {POINT(640000, 330000), POINT(290000, 600000), POINT(150000, 60000)}},
    {6U, WHITE_D65, CHOICE_CUSTOM, D65, {POINT(630000, 340000), POINT(310000, 595000), POINT(155000, 70000)}},
    {7U, WHITE_D65, CHOICE_CUSTOM, D65, {POINT(630000, 340000), POINT(310000, 595000), POINT(155000, 70000)}},
    {8U,
     CHOICE_CUSTOM,
     CHOICE_CUSTOM,
     ILLUMINANT_C,
     {POINT(681000, 319000), POINT(243000, 692000), POINT(145000, 49000)}},
    {9U, WHITE_D65, 9U, D65, {POINT(708000, 292000), POINT(170000, 797000), POINT(131000, 46000)}},
    {12U, WHITE_D65, PRIMARIES_P3, D65, {POINT(680000, 320000), POINT(265000, 690000), POINT(150000, 60000)}},
    {11U,
     WHITE_DCI,
     PRIMARIES_P3,
     POINT(314000, 351000),
     {POINT(680000, 320000), POINT(265000, 690000), POINT(150000, 60000)}},
    {22U, WHITE_D65, CHOICE_CUSTOM, D65, {POINT(630000, 340000), POINT(295000, 605000), POINT(155000, 77000)}},
};

enum { SPACES = sizeof spaces / sizeof *spaces };

/* Curves that are powers, by the exponent that turns light into samples, in ten-millionths. */
static const uint32_t gamma_22 = 4545455;
static const uint32_t gamma_28 = 3571429;

static const colour_space *find_space(uint8_t primaries) {
    for (uint32_t i = 0; i < SPACES; ++i) {
        if (spaces[i].number == primaries) {
            return &spaces[i];
        }
    }
    return NULL;
}

static bool is_near(const tit_point *a, const tit_point *b) {
    return a->x - b->x <= NEAR && b->x - a->x <= NEAR && a->y - b->y <= NEAR && b->y - a->y <= NEAR;
}

uint8_t tit_primaries_of(const tit_point *white, const tit_point rgb[3]) {
    for (uint32_t i = 0; i < SPACES; ++i) {
        const colour_space *s = &spaces[i];
        if (is_near(white, &s->white) &&
            (rgb == NULL ||
             (is_near(&rgb[0], &s->rgb[0]) && is_near(&rgb[1], &s->rgb[1]) && is_near(&rgb[2], &s->rgb[2])))) {
            return s->number;
        }
    }
    return TIT_UNKNOWN_COLOUR;
}

uint8_t tit_transfer_of_gamma(uint32_t gamma) {
    enum { APART = 2000 };
    if (gamma + APART >= gamma_22 && gamma <= gamma_22 + APART) {
        return 4U;
    }
    return (gamma + APART >= gamma_28 && gamma <= gamma_28 + APART) ? 5U : TIT_UNKNOWN_COLOUR;
}

/* The format's number for a curve, or 0 when it has none: numbers for the same curve lead to one. */
static uint8_t curve_of(uint8_t transfer) {
    switch (transfer) {
    case 1U:
    case 6U:
    case 14U:
    case 15U:
        return CURVE_709;
    case 8U:
    case 13U:
    case 16U:
    case 17U:
    case 18U:
        return transfer;
    default:
        return 0U;
    }
}

static uint32_t gamma_of(uint8_t transfer) {
    return (transfer == 4U) ? gamma_22 : (transfer == 5U) ? gamma_28 : 0U;
}

bool tit_format_is_sound(const tit_format *f) {
    const titellus_colour *c = &f->colour;
    if (c->profile != NULL) {
        return tit_is_profile(c->profile, c->profile_size, f->is_grey);
    }
    return find_space(c->primaries) != NULL && (curve_of(c->transfer) != 0U || gamma_of(c->transfer) != 0U);
}

static void put_choice(tit_bits *out, uint32_t choice) {
    static const tit_u32 field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 6U}};
    tit_put_u32(out, &field, choice);
}

static void put_depth(tit_bits *out, uint32_t bits) {
    static const tit_u32 field = {.offset = {8U, 10U, 12U, 1U}, .bits = {0U, 0U, 0U, 6U}};
    tit_put(out, 0U, 1U); /* whole numbers */
    tit_put_u32(out, &field, bits);
}

static void put_point(tit_bits *out, const tit_point *p) {
    static const tit_u32 field = {.offset = {0U, 524288U, 1048576U, 2097152U}, .bits = {19U, 19U, 20U, 21U}};
    tit_put_u32(out, &field, tit_pack_signed(p->x));
    tit_put_u32(out, &field, tit_pack_signed(p->y));
}

static bool is_srgb(const tit_format *f) {
    return f->colour.profile == NULL && f->colour.primaries == TIT_SRGB_PRIMARIES &&
           f->colour.transfer == TIT_SRGB_TRANSFER;
}

static void put_colour(tit_bits *out, const tit_format *f) {
    const titellus_colour *c = &f->colour;
    tit_put(out, 0U, 1U); /* not the usual colours */
    tit_put(out, (c->profile != NULL) ? 1U : 0U, 1U);
    put_choice(out, f->is_grey ? SPACE_GREY : 0U);
    if (c->profile != NULL) {
        return;
    }
    const colour_space *s = find_space(c->primaries);
    put_choice(out, s->white_choice);
    if (s->white_choice == CHOICE_CUSTOM) {
        put_point(out, &s->white);
    }
    if (!f->is_grey) {
        put_choice(out, s->choice);
        for (uint32_t i = 0; s->choice == CHOICE_CUSTOM && i < 3U; ++i) {
            put_point(out, &s->rgb[i]);
        }
    }
    const uint32_t gamma = gamma_of(c->transfer);
    tit_put(out, (gamma != 0U) ? 1U : 0U, 1U);
    if (gamma != 0U) {
        tit_put(out, gamma, 24U);
    } else {
        put_choice(out, curve_of(c->transfer));
    }
    put_choice(out, INTENT_RELATIVE);
}

/* How bright the largest sample is meant to be, where the curve says it. */
static uint32_t brightness_of(const tit_format *f) {
    if (f->colour.profile != NULL) {
        return 0U;
    }
    return (f->colour.transfer == CURVE_PQ) ? PQ_BRIGHTNESS : (f->colour.transfer == CURVE_HLG) ? HLG_BRIGHTNESS : 0U;
}

bool tit_put_format(tit_bits *out, tit_pool *pool, const tit_format *f, bool is_wide) {
    if (!tit_bits_reserve(out, FORMAT_BYTES)) {
        return false;
    }
    const uint32_t brightness = brightness_of(f);
    tit_put(out, 0U, 1U); /* not all defaults */
    tit_put(out, (brightness != 0U) ? 1U : 0U, 1U);
    if (brightness != 0U) {
        tit_put(out, 0U, 6U); /* not turned, no size to be shown at, no preview or animation */
    }
    put_depth(out, f->bits);
    tit_put(out, (is_wide || f->bits > TIT_NARROW_BITS) ? 0U : 1U, 1U); /* whether buffers of 16 bits suffice */
    tit_put(out, f->has_alpha ? 1U : 0U, 2U);
    if (f->has_alpha && f->bits == 8U && !f->is_multiplied) {
        tit_put(out, 1U, 1U); /* 8-bit alpha that is not multiplied in */
    } else if (f->has_alpha) {
        tit_put(out, 0U, 3U); /* the usual kind, alpha */
        put_depth(out, f->bits);
        tit_put(out, 0U, 4U); /* as large as the picture, no name */
        tit_put(out, f->is_multiplied ? 1U : 0U, 1U);
    }
    tit_put(out, 0U, 1U); /* not XYB */
    if (is_srgb(f) && !f->is_grey) {
        tit_put(out, 1U, 1U);
    } else {
        put_colour(out, f);
    }
    if (brightness != 0U) {
        tit_put(out, 0U, 1U);
        tit_put(out, brightness, 16U);
        tit_put(out, 0U, 16U + 1U + 16U); /* down to black, and nothing shown in another way */
    }
    tit_put(out, 0U, 2U); /* no extensions */
    tit_put(out, 1U, 1U); /* default transform data */
    return f->colour.profile == NULL || tit_put_profile(out, pool, f->colour.profile, f->colour.profile_size);
}
