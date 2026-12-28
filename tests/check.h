#ifndef TIT_CHECK_H
#define TIT_CHECK_H

#include <stdio.h>
#include <stdlib.h>

/* Ends the test program with the place of the first thing that is not as it should be. */
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                      \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

#endif
