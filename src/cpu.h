#ifndef PAG_CPU_H
#define PAG_CPU_H

#include <stdbool.h>

/*
 * Vector code is compiled for its processor function by function, and chosen when the program runs. PAG_PLAIN leaves
 * all of it out, for tests.
 */
#if !defined(PAG_PLAIN) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define PAG_X86 1
/* What cannot be asked for is not used either: clang knows the name of lzcnt since version 19. */
#if defined(__clang__) && (__clang_major__ < 19 || defined(__apple_build_version__))
#define PAG_AVX2 __attribute__((target("avx2,bmi,bmi2,popcnt")))
#define PAG_HAS_LZCNT 1
#else
#define PAG_AVX2 __attribute__((target("avx2,bmi,bmi2,lzcnt,popcnt")))
#define PAG_HAS_LZCNT __builtin_cpu_supports("lzcnt")
#endif
#else
#define PAG_X86 0
#endif

static inline bool pag_cpu_has_avx2(void) {
#if PAG_X86
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
           PAG_HAS_LZCNT && __builtin_cpu_supports("popcnt");
#else
    return false;
#endif
}

#endif
