#ifndef PT_BITS_IN_H
#define PT_BITS_IN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Takes bits lowest first. Behind the end come zeros, and pt_in_is_over tells when some of them were taken. */
typedef struct pt_in {
    uint64_t held;
    uint32_t count; /* bits that held is sure to have */
    uint32_t behind; /* bits held or taken that no byte stands for */
    const uint8_t *next;
    const uint8_t *end;
} pt_in;

static inline void pt_in_refill_slowly(pt_in *in) {
    while (in->count <= 56U) {
        if (in->next < in->end) {
            in->held |= (uint64_t)*in->next++ << in->count;
        } else {
            in->behind = (in->behind < 1U << 30U) ? in->behind + 8U : in->behind;
        }
        in->count += 8U;
    }
}

/* At least 56 bits are held afterwards. */
static inline void pt_in_refill(pt_in *in) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (in->end - in->next >= 8) {
        uint64_t word;
        memcpy(&word, in->next, 8);
        in->held |= word << in->count;
        in->next += (63U - in->count) >> 3U;
        in->count |= 56U;
        return;
    }
#endif
    pt_in_refill_slowly(in);
}

static inline void pt_in_drop(pt_in *in, uint32_t count) {
    in->held >>= count;
    in->count -= count;
}

/* Up to 32 bits. */
static inline uint32_t pt_in_take(pt_in *in, uint32_t count) {
    if (in->count < count) {
        pt_in_refill(in);
    }
    const uint32_t value = (uint32_t)(in->held & ((UINT64_C(1) << count) - 1U));
    pt_in_drop(in, count);
    return value;
}

static inline bool pt_in_is_over(const pt_in *in) {
    return in->behind > in->count;
}

#endif
