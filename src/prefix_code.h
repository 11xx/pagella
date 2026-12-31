#ifndef PAG_PREFIX_CODE_H
#define PAG_PREFIX_CODE_H

#include <stdint.h>
#include <string.h>

/* Prefix codes of limited length, as deflate and JPEG XL number them. */
enum {
    PAG_PREFIX_MAX_BITS = 15,
};

typedef struct pag_prefix_code {
    uint16_t bits; /* the first one lowest */
    uint16_t len;
} pag_prefix_code;

/*
 * About 16 times the binary logarithm of a number below 1 << 24, and some constant: the exponent of the floating point
 * number and the four bits behind it. All numbers are exact, so that every processor gives the same.
 */
static inline int32_t pag_logarithm(uint32_t v) {
    const float exact = (float)(int32_t)v;
    int32_t bits;
    memcpy(&bits, &exact, sizeof bits);
    return bits >> 19;
}

/* Memory that the caller lends for building a code: this many entries for each symbol. */
typedef struct pag_prefix_scratch {
    uint64_t *leaves; /* one */
    uint64_t *weight; /* one */
    uint16_t *parent; /* two */
    uint16_t *depth; /* two */
} pag_prefix_scratch;

/*
 * Gives each of up to 65536 symbols the length of its code, 0 where it never occurs. max_bits must leave room for all
 * that occur. When fewer than two do, all lengths are 0.
 */
void pag_prefix_assign_lengths(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, pag_prefix_code *codes,
                               pag_prefix_scratch scratch);

/* Numbers the codes from their lengths. */
void pag_prefix_assign_bits(pag_prefix_code *codes, uint32_t symbols);

#endif
