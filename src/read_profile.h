#ifndef TIT_READ_PROFILE_H
#define TIT_READ_PROFILE_H

#include "read_bits.h"
#include "read_guard.h"

/* Steps over the colour profile that a file may carry behind the header of the picture. */
titellus_status tit_profile_skip(tit_guard *guard, tit_in *in);

#endif
