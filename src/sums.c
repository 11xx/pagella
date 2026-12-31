#include "sums.h"

#include <string.h>

#include "vectors.h"

/* An instruction for this checksum, which most ARMs have. What is known when compiling need not be asked. */
#if PAG_ARM && (defined(__ARM_FEATURE_CRC32) || defined(__linux__))
#define PAG_ARM_CRC 1
#include <arm_acle.h>
#ifdef __ARM_FEATURE_CRC32
#define PAG_CRC
#define PAG_HAS_CRC true
#else
#include <sys/auxv.h>
#ifdef __clang__
#define PAG_CRC __attribute__((target("crc")))
#else
#define PAG_CRC __attribute__((target("+crc")))
#endif
#define PAG_HAS_CRC ((getauxval(AT_HWCAP) & (1UL << 7U)) != 0U)
#endif
#else
#define PAG_ARM_CRC 0
#endif

enum {
    BASE = 65521,
    RUN = 5504, /* bytes whose sums fit into 32 bits, whole steps of 64 */
};

/* What each byte does to the checksum, by itself and with 1 to 7 bytes behind it. */
typedef struct crc_table {
    uint32_t at[8][256];
} crc_table;

#define CRC_BIT(c) ((c) >> 1U ^ (UINT32_C(0xEDB88320) & (0U - ((c) & 1U))))
#define CRC_NIBBLE(c) CRC_BIT(CRC_BIT(CRC_BIT(CRC_BIT((uint32_t)(c)))))

static uint32_t crc_slowly(uint32_t crc, const uint8_t *p, size_t size) {
    static const uint32_t nibble[16] = {CRC_NIBBLE(0),  CRC_NIBBLE(1),  CRC_NIBBLE(2),  CRC_NIBBLE(3),
                                        CRC_NIBBLE(4),  CRC_NIBBLE(5),  CRC_NIBBLE(6),  CRC_NIBBLE(7),
                                        CRC_NIBBLE(8),  CRC_NIBBLE(9),  CRC_NIBBLE(10), CRC_NIBBLE(11),
                                        CRC_NIBBLE(12), CRC_NIBBLE(13), CRC_NIBBLE(14), CRC_NIBBLE(15)};
    for (; size > 0U; --size) {
        crc ^= *p++;
        crc = crc >> 4U ^ nibble[crc & 15U];
        crc = crc >> 4U ^ nibble[crc & 15U];
    }
    return crc;
}

/* With tables that are made for the occasion, since there is nowhere to keep them. */
static uint32_t crc_by_tables(uint32_t crc, const uint8_t *p, size_t size) {
    crc_table t;
    for (uint32_t n = 0; n < 256U; ++n) {
        const uint8_t byte = (uint8_t)n;
        t.at[0][n] = crc_slowly(0, &byte, 1);
    }
    for (uint32_t n = 0; n < 256U; ++n) {
        for (uint32_t k = 1; k < 8U; ++k) {
            t.at[k][n] = t.at[k - 1U][n] >> 8U ^ t.at[0][t.at[k - 1U][n] & 255U];
        }
    }
    for (; size >= 8U; size -= 8U, p += 8) {
        crc ^= (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U | (uint32_t)p[3] << 24U;
        crc = t.at[7][crc & 255U] ^ t.at[6][crc >> 8U & 255U] ^ t.at[5][crc >> 16U & 255U] ^ t.at[4][crc >> 24U] ^
              t.at[3][p[4]] ^ t.at[2][p[5]] ^ t.at[1][p[6]] ^ t.at[0][p[7]];
    }
    return crc_slowly(crc, p, size);
}

#if PAG_X86
#define PAG_FOLD __attribute__((target("sse4.1,pclmul")))

/* Moves 128 bits of a message further along it, by as much as the two factors stand for. */
static PAG_FOLD inline __m128i fold(__m128i x, __m128i factors) {
    return _mm_xor_si128(_mm_clmulepi64_si128(x, factors, 0x00), _mm_clmulepi64_si128(x, factors, 0x11));
}

static PAG_FOLD inline __m128i load(const uint8_t *p) {
    return _mm_loadu_si128((const __m128i *)(const void *)p);
}

/* For 64 bytes or more. The factors are powers of x modulo the polynomial: 512 bits ahead, and 128. */
static PAG_FOLD uint32_t crc_quickly(uint32_t crc, const uint8_t *p, size_t size) {
    const __m128i far = _mm_set_epi64x(0x1C6E41596, 0x154442BD4);
    const __m128i near = _mm_set_epi64x(0x0CCAA009E, 0x1751997D0);
    __m128i x[4];
    for (int i = 0; i < 4; ++i) {
        x[i] = load(p + (size_t)i * 16U);
    }
    x[0] = _mm_xor_si128(x[0], _mm_cvtsi32_si128((int)crc));
    p += 64;
    size -= 64U;
    for (; size >= 64U; size -= 64U, p += 64) {
        for (int i = 0; i < 4; ++i) {
            x[i] = _mm_xor_si128(fold(x[i], far), load(p + (size_t)i * 16U));
        }
    }
    for (int i = 1; i < 4; ++i) {
        x[i] = _mm_xor_si128(fold(x[i - 1], near), x[i]);
    }
    for (; size >= 16U; size -= 16U, p += 16) {
        x[3] = _mm_xor_si128(fold(x[3], near), load(p));
    }
    uint8_t rest[16];
    _mm_storeu_si128((__m128i *)(void *)rest, x[3]);
    return crc_slowly(crc_slowly(0, rest, sizeof rest), p, size);
}
#endif

#if PAG_ARM_CRC
static PAG_CRC uint32_t crc_quickly(uint32_t crc, const uint8_t *p, size_t size) {
    for (; size >= 8U; size -= 8U, p += 8) {
        uint64_t part;
        memcpy(&part, p, 8);
        crc = __crc32d(crc, part);
    }
    return crc_slowly(crc, p, size);
}
#endif

uint32_t pag_crc(uint32_t crc, const uint8_t *data, size_t size) {
    crc = ~crc;
#if PAG_X86
    if (size >= 64U && __builtin_cpu_supports("sse4.1") && __builtin_cpu_supports("pclmul")) {
        return ~crc_quickly(crc, data, size);
    }
#elif PAG_ARM_CRC
    if (size >= 64U && PAG_HAS_CRC) {
        return ~crc_quickly(crc, data, size);
    }
#endif
    return ~((size >= 4096U) ? crc_by_tables(crc, data, size) : crc_slowly(crc, data, size));
}

#if PAG_X86
/* Whole steps of 64 bytes, at most RUN bytes. */
static PAG_AVX2 void add_quickly(uint32_t *low, uint32_t *high, const uint8_t *p, size_t size) {
    const __m256i weights = _mm256_setr_epi8(32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14,
                                             13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i ones = _mm256_set1_epi16(1);
    __m256i sum = zero;
    __m256i before = zero; /* the sum in front of each step */
    __m256i early = zero; /* the sum of the first halves of the steps, which stand 32 bytes further from the end */
    __m256i inside = zero;
    const uint32_t steps = (uint32_t)(size / 64U);
    for (uint32_t i = 0; i < steps; ++i, p += 64) {
        const __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)p);
        const __m256i w = _mm256_loadu_si256((const __m256i *)(const void *)(p + 32));
        const __m256i v_sum = _mm256_sad_epu8(v, zero);
        before = _mm256_add_epi32(before, sum);
        early = _mm256_add_epi32(early, v_sum);
        sum = _mm256_add_epi32(sum, _mm256_add_epi32(v_sum, _mm256_sad_epu8(w, zero)));
        /* A pair is at most 255 * 63, so two of them fit into 16 bits with a sign. */
        const __m256i pairs = _mm256_add_epi16(_mm256_maddubs_epi16(v, weights), _mm256_maddubs_epi16(w, weights));
        inside = _mm256_add_epi32(inside, _mm256_madd_epi16(pairs, ones));
    }
    uint32_t parts[4][8];
    _mm256_storeu_si256((__m256i *)(void *)parts[0], sum);
    _mm256_storeu_si256((__m256i *)(void *)parts[1], before);
    _mm256_storeu_si256((__m256i *)(void *)parts[2], early);
    _mm256_storeu_si256((__m256i *)(void *)parts[3], inside);
    *high += *low * steps * 64U;
    for (int i = 0; i < 8; ++i) {
        *low += parts[0][i];
        *high += parts[1][i] * 64U + parts[2][i] * 32U + parts[3][i];
    }
}
#elif PAG_ARM
/* The same. Each of the 64 columns is summed up, which fits into 16 bits, and weighed at the end. */
static void add_quickly(uint32_t *low, uint32_t *high, const uint8_t *p, size_t size) {
    uint32x4_t sum = vdupq_n_u32(0);
    uint32x4_t before = sum; /* the sum in front of each step */
    uint16x8_t column[8] = {vdupq_n_u16(0)};
    const uint32_t steps = (uint32_t)(size / 64U);
    for (uint32_t i = 0; i < steps; ++i) {
        uint16x8_t step = vdupq_n_u16(0);
        before = vaddq_u32(before, sum);
        for (uint32_t k = 0; k < 8U; k += 2U, p += 16) {
            const uint8x16_t v = vld1q_u8(p);
            step = vpadalq_u8(step, v);
            column[k] = vaddw_u8(column[k], vget_low_u8(v));
            column[k + 1U] = vaddw_high_u8(column[k + 1U], v);
        }
        sum = vpadalq_u16(sum, step);
    }
    *high += (*low * steps + vaddvq_u32(before)) * 64U;
    *low += vaddvq_u32(sum);
    for (uint32_t i = 0; i < 64U; ++i) {
        *high += column[i / 8U][i % 8U] * (64U - i);
    }
}
#endif

static void add_slowly(uint32_t *low, uint32_t *high, const uint8_t *p, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        *low += p[i];
        *high += *low;
    }
}

uint32_t pag_adler(uint32_t adler, const uint8_t *data, size_t size) {
    uint32_t low = adler & 0xFFFFU;
    uint32_t high = adler >> 16U;
    while (size > 0U) {
        const size_t part = (size < RUN) ? size : RUN;
        size_t done = 0;
#if PAG_VECTORS
        if (pag_cpu_has_vectors()) {
            done = part & ~(size_t)63U;
            add_quickly(&low, &high, data, done);
            high %= BASE;
        }
#endif
        add_slowly(&low, &high, data + done, part - done);
        low %= BASE;
        high %= BASE;
        data += part;
        size -= part;
    }
    return high << 16U | low;
}

uint32_t pag_adler_join(uint32_t first, uint32_t second, uint64_t size) {
    const uint64_t low = first & 0xFFFFU;
    const uint64_t high = (first >> 16U) + (second >> 16U) + size % BASE * (low + BASE - 1U);
    return (uint32_t)((low + (second & 0xFFFFU) + BASE - 1U) % BASE) | (uint32_t)(high % BASE) << 16U;
}
