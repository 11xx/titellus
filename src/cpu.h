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

static inline bool tit_cpu_has_avx2(void) {
#if TIT_X86
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
           __builtin_cpu_supports("lzcnt") && __builtin_cpu_supports("popcnt");
#else
    return false;
#endif
}

#endif
