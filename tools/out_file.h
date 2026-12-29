#ifndef TIT_OUT_FILE_H
#define TIT_OUT_FILE_H

#include <stdbool.h>
#include <stdio.h>

/*
 * A file that takes its place once it is complete: until then the old one stays, which may be the very source of the
 * new one. Pipes and devices, and the standard output for "-", are written to at once.
 */
typedef struct out_file {
    FILE *stream;
    char *path; /* of the file in the end, or null when it is written to at once */
    char *early; /* where it is until then */
} out_file;

bool open_out(const char *path, out_file *out);

/* Puts the file in its place if all went well so far. False if it is not there, complete, in the end. */
bool close_out(out_file *out, bool is_complete);

#endif
