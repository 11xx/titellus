#ifndef TITELLUS_RECORDING_H
#define TITELLUS_RECORDING_H

#include "titellus.h"

/*
 * Lossless recordings of a screen, written and read as JPEG XL animations. It is part of titellus and follows the same
 * rules: see titellus.h. A recorder and a player each hold a few pictures and nothing that grows with the length of the
 * recording. One thread at a time may use one of them.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef struct titellus_recording {
    uint32_t width;
    uint32_t height;
    titellus_layout layout; /* of all frames: RGB, RGBX, BGR or BGRX; others are a bad argument */
    uint32_t ticks_per_second; /* the unit of all times, from 1 to 1 << 30 */
    /*
     * Once so many ticks have passed, the next change is written as a full frame, which needs no other. A player can go
     * to those at once. 0 stands for ten seconds, or for UINT32_MAX ticks where that is less.
     */
    uint32_t full_ticks;
    uint32_t loops; /* how often players should show all of it, or 0 for no end */
} titellus_recording;

typedef struct titellus_recorder titellus_recorder;

/*
 * The sink and the context for cancelling have to last until the recorder is closed. The sink gets each frame when the
 * next one that differs is added.
 */
titellus_status titellus_recorder_open(const titellus_recording *recording, const titellus_options *options,
                                       const titellus_sink *sink, titellus_recorder **recorder);

/*
 * Adds what the screen shows for so many ticks, at least one. The library finds out what has changed. A frame that is
 * like the one added before it only lets that one, which the sink does not have yet, last longer. After any failure but
 * a wrong argument, the recorder can only be closed.
 */
titellus_status titellus_recorder_add(titellus_recorder *recorder, const uint8_t *pixels, size_t stride,
                                      uint32_t ticks);

/* Writes the last frame, of which there has to be one. A file that ends without this can still be played so far. */
titellus_status titellus_recorder_finish(titellus_recorder *recorder);

/* Null is allowed. */
void titellus_recorder_close(titellus_recorder *recorder);

typedef struct titellus_recording_info {
    uint32_t width;
    uint32_t height;
    uint32_t ticks; /* so many of them last so many seconds */
    uint32_t seconds;
    uint32_t loops;
    bool has_other_colours; /* as in titellus_info */
} titellus_recording_info;

/* A frame as it is played. */
typedef struct titellus_shown {
    bool is_end; /* there is none, and the rest says nothing */
    uint64_t start; /* in ticks since the first frame */
    uint32_t ticks;
    titellus_rectangle changed; /* holds all pixels that differ from the frame before; without a width if none do */
} titellus_shown;

typedef struct titellus_player titellus_player;

/*
 * Opens a recording, and other animations of up to 8 bits a channel whose frames replace what they cover. The rest,
 * still pictures among it, is TITELLUS_UNSUPPORTED, which may turn out as late as when such a frame is reached. The
 * file has to stay as it is until the player is closed. Frames are given in the layout, one of colour with 8 bits.
 */
titellus_status titellus_player_open(const uint8_t *file, size_t size, const titellus_options *options,
                                     titellus_layout layout, titellus_player **player);
titellus_recording_info titellus_player_info(const titellus_player *player);

/*
 * Reads the next frame. Only pixels in the changed rectangle are written, so that the memory has to hold the frame
 * before. That rectangle is all of the picture for the first frame, and after going to another time. When the file
 * ends too early, all frames before that can be played first.
 */
titellus_status titellus_player_next(titellus_player *player, uint8_t *pixels, size_t stride, titellus_shown *shown);

/*
 * Goes to the frame that is shown at this time, or to the end if that is earlier; titellus_player_next reads it. Time 0
 * starts again. This costs what the frames since the last full one take to read, and a look at the headers of all
 * frames up to there: from the first one on, or from where the player is if that is earlier than the time.
 */
titellus_status titellus_player_seek(titellus_player *player, uint64_t time);

/* Null is allowed. */
void titellus_player_close(titellus_player *player);

#ifdef __cplusplus
}
#endif

#endif
