#include <stdlib.h>

#include "check.h"
#include "titellus-recording.h"

/* For clang's libFuzzer, as fuzz_read.c, but for the player. Recordings make a good start; see the Makefile. */
enum {
    MOST_PIXELS = 1 << 18,
    MOST_FRAMES = 30,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const titellus_options options = {.threads = 1U + (uint32_t)(size % 2U), .memory = (size_t)1U << 26U};
    titellus_player *player = NULL;
    if (titellus_player_open(data, size, &options, (titellus_layout)(size % 6U), &player) != TITELLUS_OK) {
        return 0;
    }
    const titellus_recording_info info = titellus_player_info(player);
    if ((uint64_t)info.width * info.height <= MOST_PIXELS) {
        const size_t stride = (size_t)info.width * 4U;
        uint8_t *pixels = malloc(stride * info.height);
        CHECK(pixels != NULL);
        titellus_shown shown = {.is_end = false};
        for (uint32_t i = 0; i < MOST_FRAMES && !shown.is_end; ++i) {
            if (titellus_player_next(player, pixels, stride, &shown) != TITELLUS_OK) {
                break;
            }
            CHECK(shown.is_end || shown.changed.left + shown.changed.width <= info.width);
            CHECK(shown.is_end || shown.changed.top + shown.changed.height <= info.height);
        }
        if (titellus_player_seek(player, size % 50U) == TITELLUS_OK) {
            (void)titellus_player_next(player, pixels, stride, &shown);
        }
        free(pixels);
    }
    titellus_player_close(player);
    return 0;
}
