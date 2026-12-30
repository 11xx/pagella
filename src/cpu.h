#ifndef PAG_CPU_H
#define PAG_CPU_H

#include <stdbool.h>

/*
 * Vector code is compiled for its processor function by function, and chosen when the program runs. PAG_PLAIN leaves
 * all of it out, for tests.
 */
#if !defined(PAG_PLAIN) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define PAG_X86 1
#define PAG_AVX2 __attribute__((target("avx2,bmi,bmi2,lzcnt,popcnt")))
#else
#define PAG_X86 0
#endif

static inline bool pag_cpu_has_avx2(void) {
#if PAG_X86
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
           __builtin_cpu_supports("lzcnt") && __builtin_cpu_supports("popcnt");
#else
    return false;
#endif
}

#endif
