#ifndef PAG_COPY_BACK_H
#define PAG_COPY_BACK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    PAG_COPY_MORE = 32, /* bytes behind a copy that may be written */
};

/* Repeats what stands distance bytes before to. */
static inline void pag_copy_back_plain(uint8_t *to, size_t distance, size_t length) {
    const uint8_t *stop = to + length;
    if (distance < 8U) {
        for (size_t i = 0; i < 16U; ++i) {
            to[i] = *(to + i - distance);
        }
        to += 16;
        distance *= (8U + distance - 1U) / distance; /* repeats as well, and is at least a step */
    }
    for (; to < stop; to += 16) {
        memcpy(to, to - distance, 8);
        memcpy(to + 8, to + 8 - distance, 8);
    }
}

#if PAG_X86
/* From where each of 32 bytes comes when the first ones repeat, for distances up to 16. */
#define PAG_R8(i, d)                                                                                                   \
    (i) % (d), ((i) + 1) % (d), ((i) + 2) % (d), ((i) + 3) % (d), ((i) + 4) % (d), ((i) + 5) % (d), ((i) + 6) % (d),   \
        ((i) + 7) % (d)
#define PAG_REPEAT(d) {PAG_R8(0, d), PAG_R8(8, d), PAG_R8(16, d), PAG_R8(24, d)}
static const _Alignas(32) uint8_t pag_repeat[17][32] = {
    PAG_REPEAT(16), PAG_REPEAT(1),  PAG_REPEAT(2),  PAG_REPEAT(3),  PAG_REPEAT(4),  PAG_REPEAT(5),
    PAG_REPEAT(6),  PAG_REPEAT(7),  PAG_REPEAT(8),  PAG_REPEAT(9),  PAG_REPEAT(10), PAG_REPEAT(11),
    PAG_REPEAT(12), PAG_REPEAT(13), PAG_REPEAT(14), PAG_REPEAT(15), PAG_REPEAT(16),
};

/* The same. The first 16 bytes need no decision, and most copies in photographs are not longer. */
static PAG_AVX2 inline __attribute__((always_inline)) void pag_copy_back_avx2(uint8_t *to, size_t distance,
                                                                              size_t length) {
    const uint8_t *stop = to + length;
    const uint8_t *from = to - distance;
    const __m128i first = _mm_loadu_si128((const __m128i *)(const void *)from);
    const size_t repeat = (distance < 16U) ? distance : 16U;
    const __m128i *order = (const __m128i *)(const void *)pag_repeat[repeat];
    const __m128i start = _mm_shuffle_epi8(first, _mm_load_si128(order));
    _mm_storeu_si128((__m128i *)(void *)to, start);
    if (length <= 16U) {
        return;
    }
    if (distance >= 32U) {
        to += 16;
        from += 16;
        do {
            _mm256_storeu_si256((__m256i *)(void *)to, _mm256_loadu_si256((const __m256i *)(const void *)from));
            to += 32;
            from += 32;
        } while (to < stop);
    } else if (distance >= 16U) {
        do {
            to += 16;
            from += 16;
            _mm_storeu_si128((__m128i *)(void *)to, _mm_loadu_si128((const __m128i *)(const void *)from));
        } while (to + 16 < stop);
    } else {
        const __m256i all = _mm256_inserti128_si256(_mm256_castsi128_si256(start),
                                                    _mm_shuffle_epi8(first, _mm_load_si128(order + 1)), 1);
        const size_t step = 32U - 32U % distance;
        do {
            _mm256_storeu_si256((__m256i *)(void *)to, all);
            to += step;
        } while (to < stop);
    }
}
#endif

#endif
