#ifndef PAG_BITS_IN_H
#define PAG_BITS_IN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "little.h"

/* Takes bits lowest first. Behind the end come zeros, and pag_in_is_over tells when some of them were taken. */
typedef struct pag_in {
    uint64_t held;
    uint32_t count; /* bits that held is sure to have */
    uint32_t behind; /* bits held or taken that no byte stands for */
    const uint8_t *next;
    const uint8_t *end;
} pag_in;

static inline void pag_in_refill_slowly(pag_in *in) {
    while (in->count <= 56U) {
        if (in->next < in->end) {
            in->held |= (uint64_t)*in->next++ << in->count;
        } else {
            in->behind = (in->behind < 1U << 30U) ? in->behind + 8U : in->behind;
        }
        in->count += 8U;
    }
}

/* At least 56 bits are held afterwards. There have to be 8 bytes before the end. */
static inline void pag_in_refill_quickly(pag_in *in) {
    uint64_t word;
    memcpy(&word, in->next, 8);
    in->held |= pag_little64(word) << in->count;
    in->next += (63U - in->count) >> 3U;
    in->count |= 56U;
}

/* The same anywhere. */
static inline void pag_in_refill(pag_in *in) {
    if (in->end - in->next >= 8) {
        pag_in_refill_quickly(in);
    } else {
        pag_in_refill_slowly(in);
    }
}

static inline void pag_in_drop(pag_in *in, uint32_t count) {
    in->held >>= count;
    in->count -= count;
}

/* Up to 32 bits. */
static inline uint32_t pag_in_take(pag_in *in, uint32_t count) {
    if (in->count < count) {
        pag_in_refill(in);
    }
    const uint32_t value = (uint32_t)(in->held & ((UINT64_C(1) << count) - 1U));
    pag_in_drop(in, count);
    return value;
}

static inline bool pag_in_is_over(const pag_in *in) {
    return in->behind > in->count;
}

#endif
