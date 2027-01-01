#ifndef TIT_CPU_H
#define TIT_CPU_H

#include <stdbool.h>

/*
 * Vector code is compiled for its processor function by function, and chosen when the program runs. TIT_PLAIN leaves
 * all of it out, for tests.
 */
#if !defined(TIT_PLAIN) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define TIT_X86 1
#define TIT_AVX2 __attribute__((target("avx2,bmi,bmi2,lzcnt,popcnt")))
#else
#define TIT_X86 0
#endif

/* Every 64-bit ARM has NEON, so that there is nothing to choose. */
#if !defined(TIT_PLAIN) && defined(__aarch64__) && defined(__ARM_NEON) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define TIT_ARM 1
#define TIT_AVX2
#else
#define TIT_ARM 0
#endif
#define TIT_VECTORS (TIT_X86 || TIT_ARM) /* code that vectors.h makes fit for both */

static inline bool tit_cpu_has_avx2(void) {
#if TIT_X86
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
           __builtin_cpu_supports("lzcnt") && __builtin_cpu_supports("popcnt");
#else
    return false;
#endif
}

/* Whether code under TIT_VECTORS runs here. */
static inline bool tit_cpu_has_vectors(void) {
    return TIT_ARM || tit_cpu_has_avx2();
}

#endif
