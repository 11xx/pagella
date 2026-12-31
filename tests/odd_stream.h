#ifndef PAG_ODD_STREAM_H
#define PAG_ODD_STREAM_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

/*
 * Streams of deflate with all that RFC 1951 allows and few programs write: codes of any shape and up to 15 bits, runs
 * of lengths that go on from one code to the next, single distances, empty blocks, stored ones at any bit, copies from
 * 32 KiB back. The code comes first, and symbols are drawn as often as their codes are short.
 */
static uint64_t state;

static inline uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

typedef struct odd {
    uint8_t *raw; /* what the stream unpacks to */
    size_t at, size;
    uint8_t *most; /* what each byte may be at most: 4 for a filter, and 255 elsewhere */
    size_t floor, stop; /* copies reach neither further back nor beyond */
    uint8_t *out;
    size_t out_size, out_room;
    uint32_t held, count; /* bits */
} odd;

static inline void put_bits(odd *o, uint32_t value, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        o->held |= (value >> i & 1U) << o->count++;
        if (o->count == 8U) {
            if (o->out_size == o->out_room) {
                o->out_room = o->out_room * 2U + 1000U;
                o->out = realloc(o->out, o->out_room);
                CHECK(o->out != NULL);
            }
            o->out[o->out_size++] = (uint8_t)o->held;
            o->held = o->count = 0;
        }
    }
}

typedef struct odd_code {
    uint32_t symbols;
    uint8_t length[288];
    uint16_t bits[288]; /* the first one lowest */
} odd_code;

static inline void number_code(odd_code *c) {
    uint32_t code = 0;
    for (uint32_t length = 1; length <= 15U; ++length, code <<= 1U) {
        for (uint32_t s = 0; s < c->symbols; ++s) {
            if (c->length[s] == length) {
                uint32_t turned = 0;
                for (uint32_t i = 0; i < length; ++i) {
                    turned |= (code >> i & 1U) << (length - 1U - i);
                }
                c->bits[s] = (uint16_t)turned;
                code += 1U;
            }
        }
    }
}

/* Symbols that are marked get lengths that fill the code: a tree whose leaves are split at random, or mostly the last. */
static inline void shape_code(odd_code *c, uint32_t most) {
    uint8_t depth[288] = {0};
    uint32_t marked = 0;
    for (uint32_t s = 0; s < c->symbols; ++s) {
        marked += (c->length[s] != 0U) ? 1U : 0U;
    }
    const uint32_t way = any(3);
    for (uint32_t leaves = 1; leaves < marked; ++leaves) {
        uint32_t pick = (way == 0U || any(8) == 0U) ? any(leaves) : leaves - 1U;
        for (uint32_t i = 0; way == 1U && i < leaves; ++i) {
            pick = (depth[i] < depth[pick]) ? i : pick;
        }
        while (depth[pick] == most) {
            pick = (pick + 1U) % leaves;
        }
        depth[pick] += 1U;
        depth[leaves] = depth[pick];
    }
    for (uint32_t s = 0, left = marked; s < c->symbols; ++s) {
        if (c->length[s] != 0U) {
            const uint32_t pick = any(left--);
            c->length[s] = (marked == 1U) ? 1U : depth[pick];
            depth[pick] = depth[left];
        }
    }
    number_code(c);
}

static inline void put_symbol(odd *o, const odd_code *c, uint32_t s) {
    CHECK(c->length[s] != 0U);
    put_bits(o, c->bits[s], c->length[s]);
}

/* A symbol of the code, as likely as random bits would give it. */
static inline uint32_t draw_symbol(const odd_code *c) {
    for (;;) {
        const uint32_t bits = any(1U << 15U);
        for (uint32_t s = any(c->symbols), n = 0; n < c->symbols; ++n, s = (s + 1U) % c->symbols) {
            if (c->length[s] != 0U && (bits & ((1U << c->length[s]) - 1U)) == c->bits[s]) {
                return s;
            }
        }
    }
}

/* The lengths of both codes behind each other, with runs wherever they fit and luck wants them. */
static inline void put_codes(odd *o, const odd_code *literals, const odd_code *distances) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t all[320];
    uint32_t steps[320][3];
    uint32_t count = 0;
    const uint32_t size = literals->symbols + distances->symbols;
    memcpy(all, literals->length, literals->symbols);
    memcpy(all + literals->symbols, distances->length, distances->symbols);
    odd_code lengths = {.symbols = 19};
    const uint32_t laziness = 1U + any(6);
    for (uint32_t i = 0; i < size; ++count) {
        uint32_t run = 1;
        while (i + run < size && all[i + run] == all[i]) {
            run += 1U;
        }
        uint32_t *step = steps[count];
        step[0] = all[i];
        step[1] = step[2] = 0;
        uint32_t taken = 1;
        if (i > 0U && all[i] == all[i - 1U] && run >= 3U && any(laziness) == 0U) {
            taken = 3U + any(run < 6U ? run - 2U : 4U);
            step[0] = 16, step[1] = 2, step[2] = taken - 3U;
        } else if (all[i] == 0U && run >= 11U && any(laziness) == 0U) {
            taken = 11U + any(run < 138U ? run - 10U : 128U);
            step[0] = 18, step[1] = 7, step[2] = taken - 11U;
        } else if (all[i] == 0U && run >= 3U && any(laziness) == 0U) {
            taken = 3U + any(run < 10U ? run - 2U : 8U);
            step[0] = 17, step[1] = 3, step[2] = taken - 3U;
        }
        lengths.length[step[0]] = 1;
        i += taken;
    }
    lengths.length[any(19)] = 1;
    lengths.length[0] = 1; /* a code of one symbol is not whole */
    lengths.length[18] = 1;
    shape_code(&lengths, 7);
    uint32_t given = 19;
    while (given > 4U && lengths.length[order[given - 1U]] == 0U && any(9) != 0U) {
        given -= 1U;
    }
    put_bits(o, literals->symbols - 257U, 5);
    put_bits(o, distances->symbols - 1U, 5);
    put_bits(o, given - 4U, 4);
    for (uint32_t i = 0; i < given; ++i) {
        put_bits(o, lengths.length[order[i]], 3);
    }
    for (uint32_t i = 0; i < count; ++i) {
        put_symbol(o, &lengths, steps[i][0]);
        put_bits(o, steps[i][2], steps[i][1]);
    }
}

/* How much of a copy leaves sound filters. */
static inline uint32_t fitting(const odd *o, uint32_t distance, uint32_t length) {
    for (uint32_t i = 0; i < length; ++i) {
        const size_t to = o->at + i;
        if (to >= o->stop || o->raw[o->at - distance + i % distance] > o->most[to]) {
            return i;
        }
    }
    return length;
}

/* Up to so many bytes, and a few more if the last copy is long. */
static inline void put_block(odd *o, size_t bytes, int is_last) {
    static const uint16_t length_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                             31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t length_more[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    const size_t end = (o->stop - o->at < bytes) ? o->stop : o->at + bytes;
    const uint32_t kind = any(8);
    put_bits(o, is_last ? 1U : 0U, 1);
    if (kind == 0U) {
        const uint32_t size = (uint32_t)((end - o->at < 65535U) ? end - o->at : 65535U);
        put_bits(o, 0, 2);
        put_bits(o, any(128), (8U - o->count) & 7U);
        put_bits(o, size, 16);
        put_bits(o, ~size, 16);
        for (const size_t stop = o->at + size; o->at < stop; ++o->at) {
            o->raw[o->at] = (uint8_t)any(o->most[o->at] + 1U);
            put_bits(o, o->raw[o->at], 8);
        }
        return;
    }
    odd_code literals = {.symbols = 288};
    odd_code distances = {.symbols = 32};
    if (kind == 1U) {
        for (uint32_t s = 0; s < 288U; ++s) {
            literals.length[s] = (s < 144U) ? 8 : (s < 256U) ? 9 : (s < 280U) ? 7 : 8;
        }
        memset(distances.length, 5, 32);
        number_code(&literals);
        number_code(&distances);
        put_bits(o, 1, 2);
    } else {
        literals.symbols = 257U + any(30);
        distances.symbols = 1U + any(30);
        const int is_bare = end == o->at && any(2) == 0U; /* its end is all that it has */
        const uint32_t some = is_bare ? 0U : 1U + any(any(2) != 0U ? 12 : 200);
        for (uint32_t i = 0; i < some; ++i) {
            literals.length[any(any(3) == 0U ? 257 : any(2) != 0U ? literals.symbols : 20)] = 1;
        }
        literals.length[is_bare ? 256U : any(2)] = 1; /* a sound filter can always be written */
        literals.length[256] = 1;
        for (uint32_t i = any(any(2) != 0U ? 3 : 40); i > 0U; --i) {
            distances.length[any(distances.symbols)] = 1;
        }
        shape_code(&literals, 9U + any(7));
        shape_code(&distances, 5U + any(11));
        put_bits(o, 2, 2);
        put_codes(o, &literals, &distances);
    }
    while (o->at < end) {
        const uint32_t s = draw_symbol(&literals);
        if (s < 256U && s <= o->most[o->at]) {
            put_symbol(o, &literals, s);
            o->raw[o->at++] = (uint8_t)s;
        } else if (s > 256U && s < 286U && distances.length[0] + distances.length[1] + any(9) != 0U) {
            uint32_t d = any(distances.symbols);
            for (uint32_t n = 0; n < distances.symbols && distances.length[d] == 0U; ++n) {
                d = (d + 1U) % distances.symbols;
            }
            const uint32_t more = length_more[s - 257U];
            const uint32_t length_bits = any(1U << more);
            const uint32_t distance_more = (d < 4U) ? 0U : d / 2U - 1U;
            const uint32_t distance_bits = any(1U << distance_more);
            const uint32_t distance = 1U + distance_bits + ((d < 4U) ? d : (2U + d % 2U) << distance_more);
            const uint32_t length = length_base[s - 257U] + length_bits;
            if (d < 30U && distances.length[d] != 0U && distance <= o->at - o->floor &&
                fitting(o, distance, length) == length) {
                put_symbol(o, &literals, s);
                put_bits(o, length_bits, more);
                put_symbol(o, &distances, d);
                put_bits(o, distance_bits, distance_more);
                for (uint32_t i = 0; i < length; ++i, ++o->at) {
                    o->raw[o->at] = o->raw[o->at - distance];
                }
            }
        }
    }
    put_symbol(o, &literals, 256);
}

#endif
