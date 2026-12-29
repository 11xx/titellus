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
    uint32_t ticks_per_second;
    bool any_colours; /* take them for sRGB whatever a file says */
} recording_job;

int record_pictures(const recording_job *job);
int play_pictures(const recording_job *job, const uint8_t *file, size_t size);

#endif
