#include "inflate.h"

#include <string.h>

#include "chunks.h"
#include "copy_back.h"
#include "cpu.h"
#include "little.h"

/*
 * An entry holds the bits to drop at the bottom, and above them how many literals it gives. These fill the upper bytes.
 * Without literals it is a length or a distance: the bits to drop count those that follow the code, CODE_SHIFT has the
 * code alone, and the upper half is the least value. SPECIAL marks what remains.
 */
enum {
    DROP = 63,
    COUNT_SHIFT = 6,
    ONE_LITERAL = 1 << COUNT_SHIFT,
    LITERALS = 3 << COUNT_SHIFT,
    CODE_SHIFT = 8,
    END = 1 << 13, /* with SPECIAL: the block is over */
    SPECIAL = 1 << 14,
    DEEPER = 1 << 15, /* with SPECIAL: a table from the upper half on, for as many bits as CODE_SHIFT says */
    MOST_BITS = 15,
    LITERAL_SYMBOLS = 288,
    DISTANCE_SYMBOLS = 32,
    LENGTH_SYMBOLS = 19,
    END_SYMBOL = 256,
    SMALL_INPUT = 2048, /* bytes, for which the smallest table does */
    LARGE_INPUT = 8192, /* for which a table may grow */
    JOINED_SHARE = 2, /* a power of two: an eighth of the entries have to be joined by the last bit */
};

static const uint16_t length_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_more[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                           33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

typedef enum alphabet {
    LITERALS_AND_LENGTHS,
    DISTANCES,
    CODE_LENGTHS,
} alphabet;

static inline __attribute__((always_inline)) uint32_t entry_of(alphabet of, uint32_t symbol, uint32_t bits) {
    if (of == CODE_LENGTHS) {
        return bits | symbol << 16U;
    }
    if (of == DISTANCES) {
        const uint32_t more = (symbol < 4U) ? 0U : (symbol >> 1U) - 1U;
        return (symbol > 29U) ? SPECIAL : (bits + more) | bits << CODE_SHIFT | (uint32_t)distance_base[symbol] << 16U;
    }
    if (symbol < END_SYMBOL) {
        return bits | ONE_LITERAL | symbol << 8U;
    }
    if (symbol == END_SYMBOL || symbol > 285U) {
        return bits | SPECIAL | (symbol == END_SYMBOL ? END : 0);
    }
    const uint32_t i = symbol - END_SYMBOL - 1U;
    return (bits + length_more[i]) | bits << CODE_SHIFT | (uint32_t)length_base[i] << 16U;
}

/* The next code of so many bits, whose first bit is the lowest. */
static inline uint32_t next_code(uint32_t code, uint32_t bits) {
    uint32_t bit = 1U << (bits - 1U);
    while ((code & bit) != 0U) {
        code ^= bit;
        bit >>= 1U;
    }
    return code | bit;
}

/* The symbols that have a code, by its length and then by number, so that literals come first within a length. */
typedef struct code_list {
    uint32_t used;
    uint32_t count[MOST_BITS + 1]; /* of each length */
    uint32_t literals[MOST_BITS + 1]; /* those among them below END_SYMBOL */
    uint32_t begin[MOST_BITS + 1];
    uint16_t symbol[LITERAL_SYMBOLS];
    uint16_t code[LITERAL_SYMBOLS]; /* as far as the first table goes */
} code_list;

/* False when the lengths make no code. One code of one bit will do where few may be used, or none. */
static inline __attribute__((always_inline)) bool list_codes(code_list *c, const uint8_t *lengths, uint32_t symbols,
                                                             bool may_be_few) {
    memset(c->count, 0, sizeof c->count);
    const uint32_t literals = (symbols < END_SYMBOL) ? symbols : END_SYMBOL;
    for (uint32_t s = 0; s < literals; ++s) {
        c->count[lengths[s]] += 1U;
    }
    memcpy(c->literals, c->count, sizeof c->literals);
    for (uint32_t s = literals; s < symbols; ++s) {
        c->count[lengths[s]] += 1U;
    }
    c->used = symbols - c->count[0];
    c->count[0] = 0;
    uint32_t space = 0;
    uint32_t place[MOST_BITS + 1];
    uint32_t at = 0;
    for (uint32_t bits = 0; bits <= MOST_BITS; ++bits) {
        space += c->count[bits] << (MOST_BITS - bits);
        c->begin[bits] = at;
        place[bits] = at;
        at += c->count[bits];
    }
    const bool is_few = may_be_few && (c->used == 0U || (c->used == 1U && c->count[1] == 1U));
    if (space != 1U << MOST_BITS && !is_few) {
        return false;
    }
    for (uint32_t s = 0; s < symbols; ++s) {
        if (lengths[s] != 0U) {
            c->symbol[place[lengths[s]]++] = (uint16_t)s;
        }
    }
    return true;
}

/* Codes of more than root bits get tables of their own, behind the first one. */
static inline __attribute__((always_inline)) bool build_deeper(uint32_t *table, const code_list *c, alphabet of,
                                                               uint32_t root, uint32_t room, uint32_t code) {
    const uint32_t size = 1U << root;
    uint32_t end = size;
    uint32_t begun = UINT32_MAX; /* the entry whose table is being filled */
    uint32_t first = 0;
    uint32_t deeper = 0;
    for (uint32_t bits = root + 1U; bits <= MOST_BITS; ++bits) {
        const uint16_t *symbol = c->symbol + c->begin[bits];
        for (uint32_t left = c->count[bits]; left > 0U; --left) {
            const uint32_t start = code & (size - 1U);
            if (start != begun) {
                begun = start;
                first = end;
                deeper = bits - root;
                /* As many bits as the codes that begin so need, which are the next ones. */
                uint32_t space = 1U << deeper;
                uint32_t there = left;
                while (there < space && deeper + root < MOST_BITS) {
                    space = (space - there) << 1U;
                    deeper += 1U;
                    there = c->count[deeper + root];
                }
                end += 1U << deeper;
                if (end > room) {
                    return false;
                }
                table[start] = root | SPECIAL | DEEPER | deeper << CODE_SHIFT | first << 16U;
            }
            const uint32_t entry = entry_of(of, *symbol++, bits - root);
            for (uint32_t i = code >> root; i < 1U << deeper; i += 1U << (bits - root)) {
                table[first + i] = entry;
            }
            code = next_code(code, bits);
        }
    }
    return true;
}

/* Entries for two and three literals whose codes have exactly so many bits together. */
static void join_literals(uint32_t *table, const code_list *c, uint32_t bits) {
    for (uint32_t a = 1; a < bits; ++a) {
        for (uint32_t b = 1; c->literals[a] != 0U && a + b <= bits; ++b) {
            const uint32_t left = bits - a - b;
            const uint32_t third = c->begin[left];
            const uint32_t thirds = (left != 0U) ? c->literals[left] : 0U;
            if (c->literals[b] == 0U || (left != 0U && thirds == 0U)) {
                continue;
            }
            for (uint32_t i = c->begin[a]; i < c->begin[a] + c->literals[a]; ++i) {
                const uint32_t one = bits | (left == 0U ? 2U : 3U) << COUNT_SHIFT | (uint32_t)c->symbol[i] << 8U;
                for (uint32_t j = c->begin[b]; j < c->begin[b] + c->literals[b]; ++j) {
                    const uint32_t at = c->code[i] | (uint32_t)c->code[j] << a;
                    const uint32_t two = one | (uint32_t)c->symbol[j] << 16U;
                    if (left == 0U) {
                        table[at] = two;
                    }
                    for (uint32_t k = third; k < third + thirds; ++k) {
                        table[at | (uint32_t)c->code[k] << (a + b)] = two | (uint32_t)c->symbol[k] << 24U;
                    }
                }
            }
        }
    }
}

/* How many entries join_literals makes, which is their share of a table of so many bits. */
static uint32_t count_joined(const code_list *c, uint32_t bits) {
    uint32_t pairs[PAG_LITERAL_BITS + 1] = {0};
    uint32_t sum = 0;
    for (uint32_t a = 1; a < bits; ++a) {
        for (uint32_t b = 1; b <= bits - a; ++b) {
            pairs[a + b] += c->literals[a] * c->literals[b];
        }
    }
    for (uint32_t a = 1; a < bits; ++a) {
        sum += pairs[a] * c->literals[bits - a];
    }
    return sum + pairs[bits];
}

/* A larger table takes longer to make and more of the cache. It pays when many more literals come in twos and threes. */
static uint32_t literal_root(const code_list *c, size_t input) {
    uint32_t root = (input < SMALL_INPUT) ? PAG_LEAST_LITERAL_BITS : PAG_LEAST_LITERAL_BITS + 1;
    while (input >= LARGE_INPUT && root < PAG_LITERAL_BITS &&
           count_joined(c, root + 1U) >= 1U << (root - JOINED_SHARE)) {
        root += 1U;
    }
    return root;
}

/* Makes the table for one bit, then doubles it for each further one, since a longer index only repeats what is there. */
static inline __attribute__((always_inline)) bool build(uint32_t *table, code_list *c, alphabet of, uint32_t root,
                                                        uint32_t room) {
    table[0] = SPECIAL;
    uint32_t code = 0;
    uint32_t n = 0;
    for (uint32_t bits = 1; bits <= root; ++bits) {
        memcpy(table + (1U << (bits - 1U)), table, sizeof *table << (bits - 1U));
        for (const uint32_t end = n + c->count[bits]; n < end; ++n) {
            table[code] = entry_of(of, c->symbol[n], bits);
            c->code[n] = (uint16_t)code;
            code = (n + 1U < c->used) ? next_code(code, bits) : code;
        }
        if (of == LITERALS_AND_LENGTHS) {
            join_literals(table, c, bits);
        }
    }
    return n == c->used || build_deeper(table, c, of, root, room, code);
}

static bool use_codes(pag_inflate *z, const uint8_t *lengths, uint32_t literals, uint32_t distances) {
    code_list c;
    if (lengths[END_SYMBOL] == 0U || !list_codes(&c, lengths, literals, true)) {
        return false;
    }
    z->root = literal_root(&c, (size_t)(z->in.end - z->in.next) + (z->feed != NULL ? pag_feed_left(z->feed) : 0U));
    return build(z->literals, &c, LITERALS_AND_LENGTHS, z->root, PAG_LITERAL_ENTRIES) &&
           list_codes(&c, lengths + literals, distances, true) &&
           build(z->distances, &c, DISTANCES, PAG_DISTANCE_BITS, PAG_DISTANCE_ENTRIES);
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
    if (literals > 286U) { /* two distances never occur either, but codes may list them */
        return false;
    }
    uint8_t short_lengths[LENGTH_SYMBOLS] = {0};
    for (uint32_t i = 0; i < given; ++i) {
        short_lengths[order[i]] = (uint8_t)pag_in_take(in, 3);
    }
    uint32_t table[1 << 7];
    code_list c;
    if (!list_codes(&c, short_lengths, LENGTH_SYMBOLS, false) || !build(table, &c, CODE_LENGTHS, 7, 1 << 7)) {
        return false;
    }
    uint8_t lengths[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
    const uint32_t all = literals + distances;
    for (uint32_t i = 0; i < all;) {
        pag_in_refill(in);
        const uint32_t e = table[in->held & 127U];
        pag_in_drop(in, e & DROP);
        const uint32_t symbol = e >> 16U;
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

/* The place of the next bit. */
static uint64_t bit_of(const pag_inflate *z) {
    return (uint64_t)(z->in.next - z->data) * 8U - z->in.count + z->in.behind;
}

static bool begin_block(pag_inflate *z) {
    if (z->is_last) {
        z->block = PAG_ENDED;
        return z->stop == 0U;
    }
    if (z->stop != 0U && bit_of(z) >= z->stop) {
        z->block = PAG_ENDED;
        return bit_of(z) == z->stop;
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

static bool has_more(const pag_inflate *z) {
    return z->feed != NULL && !z->feed->is_over;
}

/* Afterwards there is enough input for the codes of a block and for turns of read_quickly, or all that is left. */
static void look_ahead(pag_inflate *z) {
    if (z->in.end - z->in.next < PAG_FEED_LEAST && has_more(z)) {
        pag_feed_fill(z->feed, &z->in);
    }
}

static void put_byte(uint8_t *out, size_t i, uint8_t byte, size_t size) {
    const uint16_t wide = byte;
    if (size == 1U) {
        out[i] = byte;
    } else {
        memcpy(out + i * 2U, &wide, 2);
    }
}

static bool copy_stored(pag_inflate *z, uint8_t *out, size_t *at, size_t limit, size_t size) {
    pag_in *in = &z->in;
    size_t pos = *at;
    for (; z->stored > 0U && in->count >= 8U && pos < limit; --z->stored) { /* what was taken in advance */
        put_byte(out, pos++, (uint8_t)in->held, size);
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
            if (!has_more(z)) {
                return false;
            }
            count = there;
        }
        if (size == 1U) {
            memcpy(out + pos, in->next, count);
        }
        for (size_t i = 0; size != 1U && i < count; ++i) {
            put_byte(out, pos + i, in->next[i], size);
        }
        in->next += count;
        pos += count;
        z->stored -= (uint32_t)count;
    }
    *at = pos;
    z->block = (z->stored == 0U) ? PAG_NO_BLOCK : PAG_STORED;
    return true;
}

/* What a length or a distance adds up to with the bits behind its code. */
static inline __attribute__((always_inline)) uint32_t value_of(uint32_t e, uint64_t held) {
    return (e >> 16U) + (uint32_t)((held & ((UINT64_C(1) << (e & DROP)) - 1U)) >> (e >> CODE_SHIFT & DROP));
}

/* Where an entry of the first table leads. */
static inline __attribute__((always_inline)) uint32_t deeper_entry(const uint32_t *table, uint32_t e, uint64_t held) {
    return table[(e >> 16U) + (uint32_t)(held & ((1U << (e >> CODE_SHIFT & 15U)) - 1U))];
}

/* Writes the literals of an entry, for each of which size bytes count, and more that do not. */
static inline __attribute__((always_inline)) void put_literals(uint8_t *to, uint32_t e, size_t size) {
    if (size == 1U) {
        const uint32_t some = pag_little32(e >> 8U);
        memcpy(to, &some, 4);
    } else { /* at once, since a copy may follow that reads all of them */
        const uint64_t some = (e >> 8U & 0xFFU) | (e & 0xFF0000U) | (uint64_t)(e >> 24U) << 32U;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        const uint64_t wide = some << 48U | (some & 0xFF0000U) << 16U | (some >> 16U & 0xFF0000U);
#else
        const uint64_t wide = some;
#endif
        memcpy(to, &wide, 8);
    }
}

/* One symbol, or a few literals, at a time. It ends with the block, with the input, or a symbol behind the limit. */
static bool read_carefully(pag_inflate *z, uint8_t *out, size_t *at, size_t limit, size_t size) {
    pag_in *in = &z->in;
    size_t pos = *at;
    while (pos < limit && !pag_in_is_over(in)) {
        pag_in_refill(in);
        uint32_t e = z->literals[in->held & ((1U << z->root) - 1U)];
        if ((e & LITERALS) == 0U && (e & DEEPER) != 0U) {
            pag_in_drop(in, e & DROP);
            e = deeper_entry(z->literals, e, in->held);
        }
        const uint64_t held = in->held;
        pag_in_drop(in, e & DROP);
        if ((e & LITERALS) != 0U) {
            put_literals(out + pos * size, e, size);
            pos += e >> COUNT_SHIFT & 3U;
            continue;
        }
        if ((e & SPECIAL) != 0U) {
            z->block = PAG_NO_BLOCK;
            *at = pos;
            return (e & END) != 0U && !pag_in_is_over(in);
        }
        const uint32_t length = value_of(e, held);
        pag_in_refill(in);
        e = z->distances[in->held & ((1U << PAG_DISTANCE_BITS) - 1U)];
        if ((e & DEEPER) != 0U) {
            pag_in_drop(in, e & DROP);
            e = deeper_entry(z->distances, e, in->held);
        }
        const uint32_t distance = value_of(e, in->held);
        pag_in_drop(in, e & DROP);
        if ((e & SPECIAL) != 0U || distance > pos) {
            return false;
        }
        pag_copy_back_plain(out + pos * size, distance * size, length * size);
        pos += length;
    }
    *at = pos;
    return !pag_in_is_over(in);
}

/* Bytes that a turn of read_quickly may take from the input, with those that it only looks at. */
enum { TURN = 24 };

/*
 * The same while there is enough input for whole turns. A turn begins with an entry that was looked up before the
 * refill, because the bits that it needs were there already. This way no lookup waits for a refill.
 */
static inline __attribute__((always_inline)) bool read_quickly(pag_inflate *z, uint8_t *out, size_t *at, size_t limit,
                                                               size_t size, void (*copy)(uint8_t *, size_t, size_t)) {
    if (z->in.end - z->in.next < TURN) {
        return true;
    }
    const uint32_t *literals = z->literals;
    const uint32_t *distances = z->distances;
    const uint64_t mask = (1U << z->root) - 1U;
    const uint8_t *stop = z->in.end - TURN;
    size_t pos = *at;
    pag_in in = z->in;
    pag_in_refill_quickly(&in);
    uint32_t e = literals[in.held & mask];
#define TAKE_LITERALS()                                                                                                \
    do {                                                                                                               \
        put_literals(out + pos * size, e, size);                                                                       \
        pos += e >> COUNT_SHIFT & 3U;                                                                                  \
        pag_in_drop(&in, e & DROP);                                                                                    \
        e = literals[in.held & mask];                                                                                  \
    } while (0)
    do {
        if ((e & LITERALS) != 0U) {
            TAKE_LITERALS();
            if ((e & LITERALS) != 0U) {
                TAKE_LITERALS();
                if ((e & LITERALS) != 0U) {
                    TAKE_LITERALS();
                    pag_in_refill_quickly(&in);
                    continue;
                }
            }
        }
        if (__builtin_expect((e & SPECIAL) != 0U, 0)) {
            if ((e & DEEPER) != 0U) {
                pag_in_drop(&in, e & DROP);
                e = deeper_entry(literals, e, in.held);
            }
            if ((e & LITERALS) != 0U) {
                TAKE_LITERALS();
                pag_in_refill_quickly(&in);
                continue;
            }
            if ((e & SPECIAL) != 0U) {
                pag_in_drop(&in, e & DROP);
                z->in = in;
                z->block = PAG_NO_BLOCK;
                *at = pos;
                return (e & END) != 0U;
            }
        }
        const uint32_t length = value_of(e, in.held);
        pag_in_drop(&in, e & DROP);
        e = distances[in.held & ((1U << PAG_DISTANCE_BITS) - 1U)];
        pag_in_refill_quickly(&in);
        if (__builtin_expect((e & SPECIAL) != 0U, 0)) {
            if ((e & DEEPER) == 0U) {
                return false;
            }
            pag_in_drop(&in, e & DROP);
            e = deeper_entry(distances, e, in.held);
            if ((e & SPECIAL) != 0U) {
                return false;
            }
        }
        const uint32_t distance = value_of(e, in.held);
        pag_in_drop(&in, e & DROP);
        e = literals[in.held & mask];
        pag_in_refill_quickly(&in);
        if (distance > pos) {
            return false;
        }
        copy(out + pos * size, distance * size, length * size);
        pos += length;
    } while (pos < limit && in.next <= stop);
#undef TAKE_LITERALS
    z->in = in;
    *at = pos;
    return true;
}

#if PAG_VECTORS
static PAG_AVX2 bool read_quickly_avx2(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    return read_quickly(z, out, at, limit, 1, pag_copy_back_quickly);
}

static PAG_AVX2 bool read_wide_avx2(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    return read_quickly(z, out, at, limit, 2, pag_copy_back_quickly);
}
#endif

static bool read_coded(pag_inflate *z, uint8_t *out, size_t *at, size_t limit, size_t size) {
    bool is_fine;
#if PAG_VECTORS
    if (pag_cpu_has_vectors()) {
        is_fine = (size == 1U) ? read_quickly_avx2(z, out, at, limit) : read_wide_avx2(z, out, at, limit);
    } else
#endif
    {
        is_fine = (size == 1U) ? read_quickly(z, out, at, limit, 1, pag_copy_back_plain)
                               : read_quickly(z, out, at, limit, 2, pag_copy_back_plain);
    }
    return is_fine && (z->block != PAG_CODED || has_more(z) || read_carefully(z, out, at, limit, size));
}

static bool go_on(pag_inflate *z, uint8_t *out, size_t *at, size_t limit, size_t size) {
    switch (z->block) {
    case PAG_NO_BLOCK:
        return begin_block(z);
    case PAG_STORED:
        return copy_stored(z, out, at, limit, size);
    case PAG_CODED:
        return read_coded(z, out, at, limit, size);
    case PAG_ENDED:
        break;
    }
    return true;
}

bool pag_inflate_until(pag_inflate *z, uint8_t *out, size_t *at, size_t limit) {
    while (z->block != PAG_ENDED && *at < limit) {
        look_ahead(z);
        if (!go_on(z, out, at, limit, 1)) {
            return false;
        }
    }
    return true;
}

bool pag_inflate_wide(pag_inflate *z, uint16_t *out, size_t *at, size_t limit) {
    while (z->block != PAG_ENDED && *at < limit) {
        if (!go_on(z, (uint8_t *)(void *)out, at, limit, 2)) {
            return false;
        }
    }
    return true;
}

void pag_inflate_at(pag_inflate *z, const uint8_t *data, size_t size, uint64_t bit) {
    memset(z, 0, offsetof(pag_inflate, literals));
    z->data = data;
    z->in = (pag_in){.next = data + bit / 8U, .end = data + size};
    (void)pag_in_take(&z->in, (uint32_t)(bit & 7U));
}

/* What three lengths of a block's first code take of its 128 places. */
static void fill_space(uint8_t space[512]) {
    for (uint32_t i = 0; i < 512U; ++i) {
        const uint32_t sum = (128U >> (i & 7U) & 127U) + (128U >> (i >> 3U & 7U) & 127U) + (128U >> (i >> 6U) & 127U);
        space[i] = (uint8_t)sum;
    }
}

/* Whether these lengths, from bit 17 on, fill the code exactly. */
static bool is_full_code(const uint8_t space[512], uint64_t word, uint64_t next) {
    const uint32_t count = (uint32_t)(word >> 13U & 15U) + 4U;
    uint64_t lengths = (word >> 17U | next << 47U) & ((UINT64_C(1) << (3U * count)) - 1U);
    uint32_t sum = 0;
    for (; lengths != 0U; lengths >>= 9U) {
        sum += space[lengths & 511U];
    }
    return sum == 128U;
}

uint64_t pag_find_block(pag_inflate *z, const uint8_t *data, size_t size, uint64_t from, uint64_t end) {
    uint8_t space[512];
    fill_space(space);
    for (uint64_t at = from; at < end && at / 8U + 24U <= size; at += 48U) {
        uint64_t w;
        uint64_t next;
        memcpy(&w, data + at / 8U, 8);
        memcpy(&next, data + at / 8U + 8U, 8);
        w = pag_little64(w);
        next = pag_little64(next);
        const uint32_t odd = (uint32_t)(at & 7U);
        w = (odd != 0U) ? w >> odd | next << (64U - odd) : w;
        next >>= odd;
        /* One bit for each place: not the last block, own codes, and not too many literals and lengths. */
        uint64_t may =
            ~w & ~(w >> 1U) & w >> 2U & ~(w >> 4U & w >> 5U & w >> 6U & w >> 7U) & ((UINT64_C(1) << 48U) - 1U);
        for (; may != 0U; may &= may - 1U) {
            const uint32_t i = (uint32_t)__builtin_ctzll(may);
            const uint64_t bit = at + i;
            uint64_t a;
            uint64_t b;
            memcpy(&a, data + bit / 8U, 8);
            memcpy(&b, data + bit / 8U + 8U, 8);
            a = pag_little64(a);
            b = pag_little64(b);
            const uint32_t skip = (uint32_t)(bit & 7U);
            a = (skip != 0U) ? a >> skip | b << (64U - skip) : a;
            b >>= skip;
            if (!is_full_code(space, a, b)) {
                continue;
            }
            pag_inflate_at(z, data, size, bit);
            if (begin_block(z)) {
                return (bit < end) ? bit : end;
            }
        }
    }
    return end;
}

bool pag_inflate_finish(pag_inflate *z, uint8_t *out, size_t *at) {
    const size_t end = *at;
    while (z->block != PAG_ENDED) {
        look_ahead(z);
        const pag_in *in = &z->in;
        if (z->block == PAG_NO_BLOCK && !z->is_last && in->next == in->end && in->count == in->behind) {
            return true;
        }
        if (!go_on(z, out, at, end + 1U, 1) || *at > end) {
            return false;
        }
    }
    return true;
}

bool pag_inflate_head(pag_inflate *z) {
    look_ahead(z);
    uint8_t head[PAG_ZLIB_HEAD];
    head[0] = (uint8_t)pag_in_take(&z->in, 8);
    head[1] = (uint8_t)pag_in_take(&z->in, 8);
    return pag_is_zlib_head(head) && !pag_in_is_over(&z->in);
}

bool pag_inflate_trailer(pag_inflate *z, uint32_t *value) {
    look_ahead(z);
    pag_in *in = &z->in;
    pag_in_drop(in, in->count & 7U);
    *value = 0;
    for (int i = 0; i < 4; ++i) {
        *value = *value << 8U | pag_in_take(in, 8);
    }
    return !pag_in_is_over(in);
}
