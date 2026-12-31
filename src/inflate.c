#include "inflate.h"

#include <string.h>

#include "cpu.h"
#include "little.h"

/*
 * An entry holds the bits to drop at the bottom. Above them stands how many literals it gives, up to three, and these
 * fill the upper bytes. Without literals it is a length or a distance: the bits to drop count those that follow the
 * code, bits 8 to 12 are the code alone, and the upper half is the least value. SPECIAL marks what remains.
 */
enum {
    DROP = 31,
    COUNT_SHIFT = 5,
    LITERALS = 3 << COUNT_SHIFT,
    SPECIAL = 1 << 7,
    DEEPER = 1
        << 8, /* with SPECIAL: a table for the bits behind, as many as bits 10 to 13 say, from the upper half on */
    END = 1 << 9, /* with SPECIAL: the block is over; with neither, no code begins so */
    MOST_BITS = 15,
    LITERAL_SYMBOLS = 288,
    DISTANCE_SYMBOLS = 32,
    LENGTH_SYMBOLS = 19,
    END_SYMBOL = 256,
};

static const uint16_t length_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_more[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                           33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

static uint32_t literal_entry(uint32_t symbol, uint32_t bits) {
    if (symbol < END_SYMBOL) {
        return bits | 1U << COUNT_SHIFT | symbol << 8U;
    }
    if (symbol == END_SYMBOL) {
        return bits | SPECIAL | END;
    }
    if (symbol > 285U) {
        return bits | SPECIAL;
    }
    const uint32_t i = symbol - END_SYMBOL - 1U;
    return (bits + length_more[i]) | bits << 8U | (uint32_t)length_base[i] << 16U;
}

static uint32_t distance_entry(uint32_t symbol, uint32_t bits) {
    if (symbol > 29U) {
        return bits | SPECIAL;
    }
    const uint32_t more = (symbol < 4U) ? 0U : (symbol >> 1U) - 1U;
    return (bits + more) | bits << 8U | (uint32_t)distance_base[symbol] << 16U;
}

static uint32_t length_entry(uint32_t symbol, uint32_t bits) {
    return bits | symbol << 8U;
}

typedef uint32_t (*make_entry)(uint32_t symbol, uint32_t bits);

typedef struct table_shape {
    uint32_t root; /* bits */
    uint32_t room;
    bool may_be_short; /* one code of one bit will do, or none */
} table_shape;

/* The next code of so many bits, whose first bit is the lowest. */
static uint32_t next_code(uint32_t code, uint32_t bits) {
    uint32_t bit = 1U << (bits - 1U);
    while ((code & bit) != 0U) {
        code ^= bit;
        bit >>= 1U;
    }
    return code | bit;
}

/* False when the lengths make no code. */
static bool build(uint32_t *table, const uint8_t *lengths, uint32_t symbols, table_shape shape, make_entry make) {
    uint32_t count[MOST_BITS + 1] = {0};
    for (uint32_t s = 0; s < symbols; ++s) {
        count[lengths[s]] += 1U;
    }
    const uint32_t used = symbols - count[0];
    count[0] = 0;
    uint32_t space = 0;
    uint32_t place[MOST_BITS + 2] = {0};
    for (uint32_t bits = 1; bits <= MOST_BITS; ++bits) {
        space += count[bits] << (MOST_BITS - bits);
        place[bits + 1U] = place[bits] + count[bits];
    }
    const uint32_t full = 1U << MOST_BITS;
    const bool is_short = shape.may_be_short && (used == 0U || (used == 1U && count[1] == 1U));
    if (space != full && !is_short) {
        return false;
    }
    uint16_t sorted[LITERAL_SYMBOLS];
    for (uint32_t s = 0; s < symbols; ++s) {
        if (lengths[s] != 0U) {
            sorted[place[lengths[s]]++] = (uint16_t)s;
        }
    }
    const uint32_t size = 1U << shape.root;
    if (is_short) {
        for (uint32_t i = 0; i < size; ++i) {
            table[i] = SPECIAL;
        }
    }
    uint32_t code = 0;
    uint32_t n = 0;
    uint32_t end = size; /* of what is used */
    uint32_t begun = UINT32_MAX; /* the root entry whose table is being filled */
    uint32_t first = 0;
    uint32_t deeper = 0;
    for (uint32_t bits = 1; bits <= MOST_BITS; ++bits) {
        for (uint32_t left = count[bits]; left > 0U; --left, ++n) {
            if (bits <= shape.root) {
                const uint32_t entry = make(sorted[n], bits);
                for (uint32_t i = code; i < size; i += 1U << bits) {
                    table[i] = entry;
                }
            } else {
                const uint32_t start = code & (size - 1U);
                if (start != begun) {
                    begun = start;
                    first = end;
                    deeper = bits - shape.root;
                    /* As many bits as the codes that begin so need, which are the next ones. */
                    uint32_t room = 1U << deeper;
                    uint32_t there = left;
                    while (there < room && deeper + shape.root < MOST_BITS) {
                        room = (room - there) << 1U;
                        deeper += 1U;
                        there = count[deeper + shape.root];
                    }
                    end += 1U << deeper;
                    if (end > shape.room) {
                        return false;
                    }
                    table[start] = shape.root | SPECIAL | DEEPER | deeper << 10U | first << 16U;
                }
                const uint32_t entry = make(sorted[n], bits - shape.root);
                for (uint32_t i = code >> shape.root; i < 1U << deeper; i += 1U << (bits - shape.root)) {
                    table[first + i] = entry;
                }
            }
            if (n + 1U < used) {
                code = next_code(code, bits);
            }
        }
    }
    return true;
}

/* Lets entries give two or three literals where their codes are short enough. */
static void join_literals(uint32_t *table) {
    const uint32_t size = 1U << PAG_LITERAL_BITS;
    /* From the top down: what follows a code is found at a smaller index, which must not be joined yet. */
    for (uint32_t i = size; i-- > 0U;) {
        uint32_t e = table[i];
        uint32_t bits = e & DROP;
        if ((e & LITERALS) == 0U || bits >= PAG_LITERAL_BITS) {
            continue;
        }
        const uint32_t second = table[i >> bits];
        const uint32_t second_bits = second & DROP;
        if ((second & LITERALS) == 0U || bits + second_bits > PAG_LITERAL_BITS) {
            continue;
        }
        e = (e & 0xFF00U) | (second & 0xFF00U) << 8U;
        bits += second_bits;
        uint32_t count = 2;
        const uint32_t third = table[i >> bits];
        if (bits < PAG_LITERAL_BITS && (third & LITERALS) != 0U && bits + (third & DROP) <= PAG_LITERAL_BITS) {
            e |= (third & 0xFF00U) << 16U;
            bits += third & DROP;
            count = 3;
        }
        table[i] = e | bits | count << COUNT_SHIFT;
    }
}

static const table_shape literal_shape = {.root = PAG_LITERAL_BITS, .room = PAG_LITERAL_ENTRIES};
static const table_shape distance_shape = {
    .root = PAG_DISTANCE_BITS, .room = PAG_DISTANCE_ENTRIES, .may_be_short = true};

static bool use_codes(pag_inflate *z, const uint8_t *lengths, uint32_t literals, uint32_t distances) {
    if (lengths[END_SYMBOL] == 0U || !build(z->literals, lengths, literals, literal_shape, literal_entry) ||
        !build(z->distances, lengths + literals, distances, distance_shape, distance_entry)) {
        return false;
    }
    join_literals(z->literals);
    return true;
}

static bool use_fixed_codes(pag_inflate *z) {
    uint8_t lengths[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
    for (uint32_t s = 0; s < LITERAL_SYMBOLS; ++s) {
        lengths[s] = (s < 144U) ? 8U : (s < 256U) ? 9U : (s < 280U) ? 7U : 8U;
    }
    memset(lengths + LITERAL_SYMBOLS, 5, DISTANCE_SYMBOLS);
    return z->is_fixed || use_codes(z, lengths, LITERAL_SYMBOLS, DISTANCE_SYMBOLS);
}

static bool read_codes(pag_inflate *z) {
    static const uint8_t order[LENGTH_SYMBOLS] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    pag_in *in = &z->in;
    const uint32_t literals = pag_in_take(in, 5) + 257U;
    const uint32_t distances = pag_in_take(in, 5) + 1U;
    const uint32_t given = pag_in_take(in, 4) + 4U;
    if (literals > 286U || distances > 30U) {
        return false;
    }
    uint8_t short_lengths[LENGTH_SYMBOLS] = {0};
    for (uint32_t i = 0; i < given; ++i) {
        short_lengths[order[i]] = (uint8_t)pag_in_take(in, 3);
    }
    uint32_t table[1 << 7];
    const table_shape shape = {.root = 7, .room = 1 << 7};
    if (!build(table, short_lengths, LENGTH_SYMBOLS, shape, length_entry)) {
        return false;
    }
    uint8_t lengths[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
    const uint32_t all = literals + distances;
    for (uint32_t i = 0; i < all;) {
        pag_in_refill(in);
        const uint32_t e = table[in->held & 127U];
        pag_in_drop(in, e & DROP);
        const uint32_t symbol = e >> 8U;
        if (symbol < 16U) {
            lengths[i++] = (uint8_t)symbol;
            continue;
        }
        const uint32_t run = (symbol == 16U)   ? 3U + pag_in_take(in, 2)
                             : (symbol == 17U) ? 3U + pag_in_take(in, 3)
                                               : 11U + pag_in_take(in, 7);
        if (run > all - i || (symbol == 16U && i == 0U)) {
            return false;
        }
        memset(lengths + i, (symbol == 16U) ? lengths[i - 1U] : 0, run);
        i += run;
    }
    return !pag_in_is_over(in) && use_codes(z, lengths, literals, distances);
}

/* Drops the rest of a byte and reads how long a stored block is. */
static bool begin_stored(pag_inflate *z) {
    pag_in *in = &z->in;
    pag_in_drop(in, in->count & 7U);
    const uint32_t length = pag_in_take(in, 16);
    const uint32_t check = pag_in_take(in, 16);
    z->stored = length;
    return (length ^ check) == 0xFFFFU && !pag_in_is_over(in);
}

static bool begin_block(pag_inflate *z) {
    if (z->is_last) {
        z->block = PAG_ENDED;
        return true;
    }
    z->is_last = pag_in_take(&z->in, 1) != 0U;
    const uint32_t kind = pag_in_take(&z->in, 2);
    if (kind == 0U) {
        z->block = PAG_STORED;
        return begin_stored(z);
    }
    z->block = PAG_CODED;
    const bool is_fine = (kind == 1U) ? use_fixed_codes(z) : (kind == 2U && read_codes(z));
    z->is_fixed = kind == 1U && is_fine;
    return is_fine && !pag_in_is_over(&z->in);
}

static bool copy_stored(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    pag_in *in = &z->in;
    size_t pos = *at;
    for (; z->stored > 0U && in->count >= 8U && pos < limit; --z->stored) { /* what was taken in advance */
        out[pos++] = (uint8_t)in->held;
        pag_in_drop(in, 8);
    }
    if (pag_in_is_over(in)) {
        return false;
    }
    if (z->stored > 0U && pos < limit) {
        /* Nothing is held now, but a refill may have left bits above those that count. */
        in->held = 0;
        const size_t there = (size_t)(in->end - in->next);
        size_t count = (z->stored < limit - pos) ? z->stored : limit - pos;
        if (there < count) {
            return false;
        }
        memcpy(out + pos, in->next, count);
        in->next += count;
        pos += count;
        z->stored -= (uint32_t)count;
    }
    *at = pos;
    z->block = (z->stored == 0U) ? PAG_NO_BLOCK : PAG_STORED;
    return true;
}

/* Writes up to 31 bytes more than it should. */
static inline void copy_back(uint8_t *to, size_t distance, size_t length) {
    const uint8_t *stop = to + length;
    const uint8_t *from = to - distance;
    while (distance < 32U) { /* what repeats grows until a whole step fits */
        for (size_t i = 0; i < distance; i += 8U) {
            memcpy(to + i, from + i, 8);
        }
        to += distance;
        distance *= 2U;
        if (to >= stop) {
            return;
        }
    }
    do {
        memcpy(to, from, 32);
        to += 32;
        from += 32;
    } while (to < stop);
}

static inline __attribute__((always_inline)) bool read_coded(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    pag_in in = z->in;
    size_t pos = *at;
    bool is_fine = true;
    const uint64_t mask = (1U << PAG_LITERAL_BITS) - 1U;
    while (pos < limit) {
        pag_in_refill(&in);
        uint32_t e = z->literals[in.held & mask];
        if ((e & LITERALS) != 0U) {
            uint32_t some = pag_little32(e >> 8U);
            memcpy(out + pos, &some, 4);
            pos += e >> COUNT_SHIFT & 3U;
            pag_in_drop(&in, e & DROP);
            e = z->literals[in.held & mask];
            if ((e & LITERALS) != 0U) {
                some = pag_little32(e >> 8U);
                memcpy(out + pos, &some, 4);
                pos += e >> COUNT_SHIFT & 3U;
                pag_in_drop(&in, e & DROP);
                e = z->literals[in.held & mask];
                if ((e & LITERALS) != 0U) {
                    some = pag_little32(e >> 8U);
                    memcpy(out + pos, &some, 4);
                    pos += e >> COUNT_SHIFT & 3U;
                    pag_in_drop(&in, e & DROP);
                    continue;
                }
            }
            pag_in_refill(&in);
        }
        if (__builtin_expect((e & SPECIAL) != 0U, 0)) {
            if ((e & DEEPER) != 0U) {
                pag_in_drop(&in, PAG_LITERAL_BITS);
                e = z->literals[(e >> 16U) + (uint32_t)(in.held & ((1U << (e >> 10U & 15U)) - 1U))];
            }
            if ((e & LITERALS) != 0U) {
                out[pos++] = (uint8_t)(e >> 8U);
                pag_in_drop(&in, e & DROP);
                continue;
            }
            if ((e & SPECIAL) != 0U) {
                pag_in_drop(&in, e & DROP);
                is_fine = (e & END) != 0U;
                z->block = PAG_NO_BLOCK;
                break;
            }
        }
        const uint32_t length =
            (e >> 16U) + ((uint32_t)(in.held & ((UINT64_C(1) << (e & DROP)) - 1U)) >> (e >> 8U & DROP));
        pag_in_drop(&in, e & DROP);
        e = z->distances[in.held & ((1U << PAG_DISTANCE_BITS) - 1U)];
        if (__builtin_expect((e & SPECIAL) != 0U, 0)) {
            if ((e & DEEPER) != 0U) {
                pag_in_drop(&in, PAG_DISTANCE_BITS);
                e = z->distances[(e >> 16U) + (uint32_t)(in.held & ((1U << (e >> 10U & 15U)) - 1U))];
            }
            if ((e & SPECIAL) != 0U) {
                is_fine = false;
                break;
            }
        }
        const uint32_t distance =
            (e >> 16U) + ((uint32_t)(in.held & ((UINT64_C(1) << (e & DROP)) - 1U)) >> (e >> 8U & DROP));
        pag_in_drop(&in, e & DROP);
        if (distance > pos) {
            is_fine = false;
            break;
        }
        copy_back(out + pos, distance, length);
        pos += length;
    }
    z->in = in;
    *at = pos;
    return is_fine && !pag_in_is_over(&in);
}

#if PAG_X86
static PAG_AVX2 bool read_coded_avx2(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    return read_coded(z, out, at, limit);
}
#endif

static bool read_coded_plain(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    return read_coded(z, out, at, limit);
}

static bool go_on(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    switch (z->block) {
    case PAG_NO_BLOCK:
        return begin_block(z);
    case PAG_STORED:
        return copy_stored(z, out, at, limit);
    case PAG_CODED:
#if PAG_X86
        if (pag_cpu_has_avx2()) {
            return read_coded_avx2(z, out, at, limit);
        }
#endif
        return read_coded_plain(z, out, at, limit);
    case PAG_ENDED:
        break;
    }
    return true;
}

bool pag_inflate_until(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    while (z->block != PAG_ENDED && *at < limit) {
        if (!go_on(z, out, at, limit)) {
            return false;
        }
    }
    return true;
}

bool pag_inflate_finish(pag_inflate *z, uint8_t *out, size_t at) {
    size_t end = at;
    while (z->block != PAG_ENDED) {
        const pag_in *in = &z->in;
        if (z->block == PAG_NO_BLOCK && !z->is_last && in->next == in->end && in->count == in->behind) {
            return true;
        }
        if (!go_on(z, out, &end, at + 1U) || end > at) {
            return false;
        }
    }
    return true;
}

bool pag_inflate_trailer(pag_inflate *z, uint32_t *value) {
    pag_in *in = &z->in;
    pag_in_drop(in, in->count & 7U);
    *value = 0;
    for (int i = 0; i < 4; ++i) {
        *value = *value << 8U | pag_in_take(in, 8);
    }
    return !pag_in_is_over(in);
}
