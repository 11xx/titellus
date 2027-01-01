#ifndef TIT_CHECK_H
#define TIT_CHECK_H

#include <stdint.h>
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

/*
 * The one argument of tests with many cases: 1, or none, for all of them, and n for each n-th. Cases often differ by
 * their number modulo something small, which n should have no divisor in common with.
 */
static inline uint32_t step_of(int count, char **arguments) {
    const uint32_t step = (count > 1) ? (uint32_t)strtoul(arguments[1], NULL, 10) : 1U;
    CHECK(step > 0U);
    return step;
}

#endif
