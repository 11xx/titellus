#ifndef TIT_TOOL_RECORDING_H
#define TIT_TOOL_RECORDING_H

#include "titellus-recording.h"

/*
 * Recordings from PNG pictures and back. In a folder, pictures follow each other by their names, and one whose name
 * ends in -5.png is shown for 5 ticks, any other for one. That is how a recording is unpacked too. Both functions
 * return the status of the program, after saying what went wrong.
 */
typedef struct recording_job {
    const char *const *from; /* pictures, or one folder of them; or the recording */
    int count;
    const char *to; /* the recording, or the folder, which is made if it is not there */
    titellus_options options;
    uint32_t ticks_per_second; /* when a recording is played raw, the frames a second, or 0 for one each tick */
    bool any_colours; /* take them for sRGB whatever a file says */
    uint32_t width; /* of raw frames that are recorded */
    uint32_t height;
    titellus_layout layout; /* of raw frames */
    bool is_timed; /* raw frames are played when they are due, and not as soon as they are taken */
} recording_job;

int record_pictures(const recording_job *job);
int play_pictures(const recording_job *job, const uint8_t *file, size_t size);

/*
 * The same with raw frames, which come from a file or pipe or go to one, each right behind the last and without gaps
 * between rows. All are shown for the same time, so that one of the recording may be given more than once, or never.
 */
int record_raw(const recording_job *job);
int play_raw(const recording_job *job, const uint8_t *file, size_t size);

#endif
