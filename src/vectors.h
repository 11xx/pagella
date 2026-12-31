#ifndef PAG_VECTORS_H
#define PAG_VECTORS_H

#include "cpu.h"

/*
 * Vector code is written once, with the names that Intel gave its operations. For ARM this file says what they mean
 * there: a register of 256 bits is two of 128. Only the operations and the constants that are in use are there.
 */
#if PAG_X86
#include <immintrin.h>
#elif PAG_ARM
#include <arm_neon.h>

typedef uint8x16_t __m128i;
typedef struct __m256i {
    __m128i low, high;
} __m256i;
typedef __m256i __m256;

#define PAG_OF_TWO(NAME, WIDE, EXPRESSION)                                                                             \
    static inline __m128i _mm_##NAME(__m128i a, __m128i b) {                                                           \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_##WIDE(__m256i a, __m256i b) {                                                        \
        return (__m256i){_mm_##NAME(a.low, b.low), _mm_##NAME(a.high, b.high)};                                        \
    }
#define PAG_SHIFT(NAME, EXPRESSION)                                                                                    \
    static inline __m128i _mm_##NAME(__m128i a, int n) {                                                               \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_##NAME(__m256i a, int n) {                                                            \
        return (__m256i){_mm_##NAME(a.low, n), _mm_##NAME(a.high, n)};                                                 \
    }
#define PAG_ALL(NAME, KIND, EXPRESSION)                                                                                \
    static inline __m128i _mm_set1_##NAME(KIND v) {                                                                    \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_set1_##NAME(KIND v) {                                                                 \
        return (__m256i){_mm_set1_##NAME(v), _mm_set1_##NAME(v)};                                                      \
    }

PAG_ALL(epi8, int, vdupq_n_s8((int8_t)v))
PAG_ALL(epi16, int, vdupq_n_s16((int16_t)v))
PAG_ALL(epi32, int, vdupq_n_s32(v))

PAG_OF_TWO(and_si128, and_si256, a &b)
PAG_OF_TWO(or_si128, or_si256, a | b)
PAG_OF_TWO(xor_si128, xor_si256, a ^ b)
PAG_OF_TWO(add_epi8, add_epi8, a + b)
PAG_OF_TWO(add_epi16, add_epi16, (uint16x8_t)a + (uint16x8_t)b)
PAG_OF_TWO(sub_epi16, sub_epi16, (uint16x8_t)a - (uint16x8_t)b)
PAG_OF_TWO(cmpeq_epi8, cmpeq_epi8, vceqq_u8(a, b))
PAG_OF_TWO(min_epi16, min_epi16, vminq_s16((int16x8_t)a, (int16x8_t)b))
PAG_OF_TWO(max_epi16, max_epi16, vmaxq_s16((int16x8_t)a, (int16x8_t)b))
PAG_OF_TWO(cmpgt_epi16, cmpgt_epi16, vcgtq_s16((int16x8_t)a, (int16x8_t)b))

/* A place from 128 on gives 0, and any other one counts by its last four bits. */
PAG_OF_TWO(shuffle_epi8, shuffle_epi8, vqtbl1q_u8(a, b &vdupq_n_u8(0x8F)))
PAG_OF_TWO(packus_epi16, packus_epi16, vqmovun_high_s16(vqmovun_s16((int16x8_t)a), (int16x8_t)b))
PAG_OF_TWO(unpacklo_epi8, unpacklo_epi8, vzip1q_u8(a, b))
PAG_OF_TWO(unpackhi_epi8, unpackhi_epi8, vzip2q_u8(a, b))
PAG_OF_TWO(unpacklo_epi16, unpacklo_epi16, vzip1q_u16((uint16x8_t)a, (uint16x8_t)b))
PAG_OF_TWO(unpackhi_epi16, unpackhi_epi16, vzip2q_u16((uint16x8_t)a, (uint16x8_t)b))
PAG_OF_TWO(unpacklo_epi32, unpacklo_epi32, vzip1q_u32((uint32x4_t)a, (uint32x4_t)b))
PAG_OF_TWO(unpackhi_epi32, unpackhi_epi32, vzip2q_u32((uint32x4_t)a, (uint32x4_t)b))

PAG_SHIFT(srli_epi16, (uint16x8_t)a >> n)

/* By bytes. The numbers have to be constants, which only macros pass on. */
#define _mm_slli_si128(A, N) vextq_u8(vdupq_n_u8(0), (A), 16 - (N))
#define _mm_setr_epi8(...) ((__m128i)(int8x16_t){__VA_ARGS__})

/* For four times the first place, or the last one. */
static inline __m128i _mm_shuffle_epi32(__m128i a, int n) {
    return (__m128i)((n == 0) ? vdupq_laneq_u32((uint32x4_t)a, 0) : vdupq_laneq_u32((uint32x4_t)a, 3));
}

static inline __m128i _mm_blendv_epi8(__m128i a, __m128i b, __m128i mask) {
    return vbslq_u8((__m128i)((int8x16_t)mask >> 7), b, a);
}

static inline __m256i _mm256_blendv_epi8(__m256i a, __m256i b, __m256i mask) {
    return (__m256i){_mm_blendv_epi8(a.low, b.low, mask.low), _mm_blendv_epi8(a.high, b.high, mask.high)};
}

/* For the first two places. */
static inline __m256i _mm256_blend_epi32(__m256i a, __m256i b, int n) {
    (void)n;
    return (__m256i){(__m128i)vcopyq_laneq_u64((uint64x2_t)a.low, 0, (uint64x2_t)b.low, 0), a.high};
}

/* For every other number, from the first or the second on. */
static inline __m256i _mm256_shuffle_ps(__m256i a, __m256i b, int n) {
    return (n & 1) != 0 ? (__m256i){(__m128i)vuzp2q_u32((uint32x4_t)a.low, (uint32x4_t)b.low),
                                    (__m128i)vuzp2q_u32((uint32x4_t)a.high, (uint32x4_t)b.high)}
                        : (__m256i){(__m128i)vuzp1q_u32((uint32x4_t)a.low, (uint32x4_t)b.low),
                                    (__m128i)vuzp1q_u32((uint32x4_t)a.high, (uint32x4_t)b.high)};
}

static inline __m128i _mm_cvtepu8_epi16(__m128i a) {
    return (__m128i)vmovl_u8(vget_low_u8(a));
}

static inline __m128i _mm_cvtsi64_si128(long long v) {
    return (__m128i)vsetq_lane_s64(v, vdupq_n_s64(0), 0);
}

static inline long long _mm_cvtsi128_si64(__m128i a) {
    return vgetq_lane_s64((int64x2_t)a, 0);
}

/* A bit for every byte, which is 0x00 or 0xFF. */
static inline int _mm256_movemask_epi8(__m256i a) {
    const uint8x16_t bit = (uint8x16_t)vdupq_n_u64(0x8040201008040201U);
    const uint8x16_t pairs = vpaddq_u8(vandq_u8(a.low, bit), vandq_u8(a.high, bit));
    const uint8x16_t fours = vpaddq_u8(pairs, pairs);
    return vgetq_lane_s32((int32x4_t)vpaddq_u8(fours, fours), 0);
}

static inline __m128i _mm_setzero_si128(void) {
    return vdupq_n_u8(0);
}

static inline __m128i _mm_cvtsi32_si128(int v) {
    return (__m128i)vsetq_lane_s32(v, vdupq_n_s32(0), 0);
}

static inline __m128i _mm_loadu_si128(const __m128i *p) {
    return vld1q_u8((const uint8_t *)p);
}

static inline void _mm_storeu_si128(__m128i *p, __m128i a) {
    vst1q_u8((uint8_t *)p, a);
}

static inline __m128i _mm_loadl_epi64(const __m128i *p) {
    return vcombine_u8(vld1_u8((const uint8_t *)p), vdup_n_u8(0));
}

static inline __m256i _mm256_loadu_si256(const __m256i *p) {
    const uint8_t *bytes = (const uint8_t *)p; /* which need not be aligned */
    return (__m256i){vld1q_u8(bytes), vld1q_u8(bytes + 16)};
}

static inline void _mm256_storeu_si256(__m256i *p, __m256i a) {
    vst1q_u8((uint8_t *)p, a.low);
    vst1q_u8((uint8_t *)p + 16, a.high);
}

static inline __m256i _mm256_setzero_si256(void) {
    return (__m256i){vdupq_n_u8(0), vdupq_n_u8(0)};
}

#define _mm_load_si128 _mm_loadu_si128
#define _mm256_set_m128i(HIGH, LOW) ((__m256i){(LOW), (HIGH)})
#define _MM_SHUFFLE(D, C, B, A) ((D) << 6 | (C) << 4 | (B) << 2 | (A))

/* What is not said about the upper half may be anything. */
static inline __m256i _mm256_broadcastsi128_si256(__m128i a) {
    return (__m256i){a, a};
}
#define _mm256_castsi128_si256 _mm256_broadcastsi128_si256
#define _mm256_castsi256_si128(A) ((A).low)
#define _mm256_castsi256_ps(A) (A)
#define _mm256_castps_si256(A) (A)

static inline __m128i _mm256_extracti128_si256(__m256i a, int n) {
    return (n == 0) ? a.low : a.high;
}

static inline __m256i _mm256_inserti128_si256(__m256i a, __m128i b, int n) {
    return (n == 0) ? (__m256i){b, a.high} : (__m256i){a.low, b};
}

static inline __m256i _mm256_permute2x128_si256(__m256i a, __m256i b, int n) {
    const __m256i low = (n & 2) != 0 ? b : a;
    const __m256i high = (n & 32) != 0 ? b : a;
    return (__m256i){(n & 1) != 0 ? low.high : low.low, (n & 16) != 0 ? high.high : high.low};
}

static inline uint64x1_t pag_part(__m256i a, int n) {
    const uint64x2_t half = (uint64x2_t)((n & 2) != 0 ? a.high : a.low);
    return (n & 1) != 0 ? vget_high_u64(half) : vget_low_u64(half);
}

static inline __m256i _mm256_permute4x64_epi64(__m256i a, int n) {
    return (__m256i){(__m128i)vcombine_u64(pag_part(a, n), pag_part(a, n >> 2)),
                     (__m128i)vcombine_u64(pag_part(a, n >> 4), pag_part(a, n >> 6))};
}

#endif

#endif
