#include "deflate.h"

#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "little.h"
#include "prefix_code.h"
#include "steps.h"
#include "thorough.h"

enum {
    STORED = 65535,
    LENGTH_SYMBOLS = 19,
    FIXED_SYMBOLS = 288, /* two of them never occur */
    MOST_SYMBOLS = PAG_LITERAL_SYMBOLS + PAG_DISTANCE_SYMBOLS,
    /* Four literals fit beside the seven bits that a flush may leave. */
    MOST_LITERAL_BITS = 14,
    MOST_DISTANCE_BITS = 15,
};

typedef struct bit_out {
    uint64_t held;
    uint32_t count;
    uint8_t *to;
} bit_out;

struct pag_deflate {
    pag_steps *steps; /* or null, and then the next one is there */
    pag_thorough *thorough;
    pag_prefix_code literal[FIXED_SYMBOLS];
    pag_prefix_code distance[PAG_DISTANCE_SYMBOLS];
};

pag_deflate *pag_deflate_new(size_t most, bool is_thorough) {
    pag_deflate *d = malloc(sizeof *d);
    if (d != NULL) {
        d->steps = is_thorough ? NULL : pag_steps_new(most);
        d->thorough = is_thorough ? pag_thorough_new() : NULL;
        if (d->steps == NULL && d->thorough == NULL) {
            free(d);
            return NULL;
        }
    }
    return d;
}

void pag_deflate_free(pag_deflate *d) {
    if (d != NULL) {
        pag_steps_free(d->steps);
        pag_thorough_free(d->thorough);
        free(d);
    }
}

size_t pag_deflate_bound(size_t size) {
    /* A block is stored when its codes would take more. The smallest ones but the last have 1500 bytes. */
    return size + (size / 1024U + 2U) * 8U + 64U;
}

static inline void put(bit_out *o, uint64_t bits, uint32_t count) {
    o->held |= bits << o->count;
    o->count += count;
}

static inline void flush(bit_out *o) {
    const uint64_t bits = pag_little64(o->held);
    memcpy(o->to, &bits, 8);
    o->to += o->count >> 3U;
    o->held >>= o->count & ~7U;
    o->count &= 7U;
}

static void end_byte(bit_out *o) {
    o->count = (o->count + 7U) & ~7U;
    flush(o);
}

/* Gives lengths to at least two codes, since some readers want no fewer. */
static void choose_lengths(const uint32_t *freq, uint32_t symbols, uint32_t most, pag_prefix_code *codes) {
    uint64_t leaves[PAG_LITERAL_SYMBOLS];
    uint64_t weight[PAG_LITERAL_SYMBOLS];
    uint16_t parent[2 * PAG_LITERAL_SYMBOLS];
    uint16_t depth[2 * PAG_LITERAL_SYMBOLS];
    pag_prefix_assign_lengths(freq, symbols, most, codes, (pag_prefix_scratch){leaves, weight, parent, depth});
    uint32_t used = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        used += (freq[s] != 0U) ? 1U : 0U;
    }
    for (uint32_t s = 0, spare = (used < 2U) ? 2U - used : 0U; used < 2U && s < symbols; ++s) {
        if (freq[s] != 0U || spare > 0U) {
            codes[s].len = 1;
            spare -= (freq[s] == 0U) ? 1U : 0U;
        }
    }
}

/* What a block says of its codes. */
typedef struct code_head {
    uint8_t symbols[MOST_SYMBOLS];
    uint8_t more[MOST_SYMBOLS];
    uint32_t count, literals, distances, lengths;
    pag_prefix_code codes[LENGTH_SYMBOLS];
    uint64_t bits;
} code_head;

static const uint8_t length_order[LENGTH_SYMBOLS] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
static const uint8_t run_more[LENGTH_SYMBOLS] = {[16] = 2, [17] = 3, [18] = 7};

static void plan_head(const pag_deflate *d, code_head *h) {
    *h = (code_head){.literals = PAG_LITERAL_SYMBOLS, .distances = PAG_DISTANCE_SYMBOLS, .lengths = LENGTH_SYMBOLS};
    while (h->literals > PAG_FIRST_LENGTH && d->literal[h->literals - 1U].len == 0U) {
        h->literals -= 1U;
    }
    while (h->distances > 1U && d->distance[h->distances - 1U].len == 0U) {
        h->distances -= 1U;
    }
    uint8_t all[MOST_SYMBOLS];
    const uint32_t total = h->literals + h->distances;
    for (uint32_t i = 0; i < total; ++i) {
        all[i] = (uint8_t)((i < h->literals) ? d->literal[i].len : d->distance[i - h->literals].len);
    }
    uint32_t freq[LENGTH_SYMBOLS] = {0};
    for (uint32_t i = 0; i < total;) {
        uint32_t run = 1;
        while (i + run < total && all[i + run] == all[i]) {
            run += 1U;
        }
        uint8_t symbol = all[i];
        uint32_t more = 0;
        if (symbol == 0U && run >= 3U) {
            run = (run < 138U) ? run : 138U;
            symbol = (run < 11U) ? 17 : 18;
            more = run - ((run < 11U) ? 3U : 11U);
        } else if (symbol != 0U && i > 0U && all[i - 1U] == symbol && run >= 3U) {
            run = (run < 6U) ? run : 6U;
            symbol = 16;
            more = run - 3U;
        } else {
            run = 1;
        }
        h->symbols[h->count] = symbol;
        h->more[h->count++] = (uint8_t)more;
        freq[symbol] += 1U;
        i += run;
    }
    choose_lengths(freq, LENGTH_SYMBOLS, 7, h->codes);
    pag_prefix_assign_bits(h->codes, LENGTH_SYMBOLS);
    while (h->lengths > 4U && h->codes[length_order[h->lengths - 1U]].len == 0U) {
        h->lengths -= 1U;
    }
    h->bits = 17U + 3U * (uint64_t)h->lengths;
    for (uint32_t s = 0; s < LENGTH_SYMBOLS; ++s) {
        h->bits += (uint64_t)freq[s] * (h->codes[s].len + (uint32_t)run_more[s]);
    }
}

static void write_head(bit_out *o, const code_head *h, bool is_last) {
    put(o, (is_last ? 1U : 0U) | 2U << 1U, 3);
    put(o, h->literals - PAG_FIRST_LENGTH, 5);
    put(o, h->distances - 1U, 5);
    put(o, h->lengths - 4U, 4);
    flush(o);
    for (uint32_t i = 0; i < h->lengths; ++i) {
        put(o, h->codes[length_order[i]].len, 3);
        flush(o);
    }
    for (uint32_t i = 0; i < h->count; ++i) {
        const uint8_t s = h->symbols[i];
        put(o, h->codes[s].bits, h->codes[s].len);
        put(o, h->more[i], run_more[s]);
        flush(o);
    }
}

static uint32_t fixed_length(uint32_t symbol) {
    return (symbol < 144U || symbol >= 280U) ? 8U : (symbol < 256U) ? 9U : 7U;
}

static uint64_t coded_bits(const pag_deflate *d, const pag_block *b) {
    uint64_t bits = 0;
    for (uint32_t s = 0; s < PAG_LITERAL_SYMBOLS; ++s) {
        const uint32_t more = (s >= PAG_FIRST_LENGTH) ? pag_length_more[s - PAG_FIRST_LENGTH] : 0U;
        bits += (uint64_t)b->literal_freq[s] * (d->literal[s].len + more);
    }
    for (uint32_t s = 0; s < PAG_DISTANCE_SYMBOLS; ++s) {
        bits += (uint64_t)b->distance_freq[s] * (d->distance[s].len + pag_distance_more(s));
    }
    return bits;
}

/* What the codes that every reader knows would take. */
static uint64_t fixed_bits(const pag_block *b) {
    uint64_t bits = 3;
    for (uint32_t s = 0; s < PAG_LITERAL_SYMBOLS; ++s) {
        const uint32_t more = (s >= PAG_FIRST_LENGTH) ? pag_length_more[s - PAG_FIRST_LENGTH] : 0U;
        bits += (uint64_t)b->literal_freq[s] * (fixed_length(s) + more);
    }
    for (uint32_t s = 0; s < PAG_DISTANCE_SYMBOLS; ++s) {
        bits += (uint64_t)b->distance_freq[s] * (5U + pag_distance_more(s));
    }
    return bits;
}

/* The codes that every reader knows, which small blocks do not have to describe. */
static void use_fixed(pag_deflate *d) {
    for (uint32_t s = 0; s < FIXED_SYMBOLS; ++s) {
        d->literal[s].len = (uint16_t)fixed_length(s);
    }
    for (uint32_t s = 0; s < PAG_DISTANCE_SYMBOLS; ++s) {
        d->distance[s].len = 5;
    }
}

/* What stored blocks take behind so many bits that a byte has already. */
static uint64_t stored_bits(uint32_t count, size_t size) {
    const uint64_t blocks = (size == 0U) ? 1U : ((uint64_t)size + STORED - 1U) / STORED;
    return ((count + 3U + 7U) & ~7U) - count + 32U + (blocks - 1U) * 40U + (uint64_t)size * 8U;
}

static void write_stored(bit_out *o, const uint8_t *data, size_t size, bool is_last) {
    do {
        const size_t part = (size < STORED) ? size : STORED;
        size -= part;
        put(o, (is_last && size == 0U) ? 1U : 0U, 3);
        end_byte(o);
        put(o, part | ((uint64_t)(~part & 0xFFFFU) << 16U), 32);
        flush(o);
        memcpy(o->to, data, part);
        o->to += part;
        data += part;
    } while (size > 0U);
}

/* A code and the bits behind it: their number in the lowest byte. */
typedef struct out_tables {
    uint32_t literal[256];
    uint32_t length[PAG_MOST_MATCH + 1];
} out_tables;

static inline __attribute__((always_inline)) void write_steps(const pag_deflate *d, const pag_block *b, bit_out *out,
                                                              const uint8_t *p) {
    out_tables t;
    for (uint32_t s = 0; s < 256U; ++s) {
        t.literal[s] = (uint32_t)d->literal[s].bits << 8U | d->literal[s].len;
    }
    for (uint32_t n = 3; n <= PAG_MOST_MATCH; ++n) {
        const uint32_t s = pag_length_symbol(n);
        const pag_prefix_code c = d->literal[PAG_FIRST_LENGTH + s];
        t.length[n] = ((n - pag_length_base[s]) << c.len | c.bits) << 8U | (uint32_t)(c.len + pag_length_more[s]);
    }
    bit_out o = *out;
    for (uint32_t i = 0; i < b->count; ++i) {
        const pag_step s = b->steps[i];
        uint32_t left = s.literals;
        for (; left >= 4U; left -= 4U, p += 4) {
            for (int k = 0; k < 4; ++k) {
                put(&o, t.literal[p[k]] >> 8U, t.literal[p[k]] & 255U);
            }
            flush(&o);
        }
        for (; left > 0U; --left, ++p) {
            put(&o, t.literal[*p] >> 8U, t.literal[*p] & 255U);
        }
        flush(&o);
        if (s.length == 0U) {
            break;
        }
        const uint32_t symbol = pag_distance_symbol(s.distance);
        put(&o, t.length[s.length] >> 8U, t.length[s.length] & 255U);
        put(&o, d->distance[symbol].bits, d->distance[symbol].len);
        put(&o, s.distance + 1U - pag_distance_base[symbol], pag_distance_more(symbol));
        flush(&o);
        p += s.length;
    }
    put(&o, d->literal[PAG_END_SYMBOL].bits, d->literal[PAG_END_SYMBOL].len);
    flush(&o);
    *out = o;
}

#if PAG_X86
static PAG_AVX2 void write_steps_avx2(const pag_deflate *d, const pag_block *b, bit_out *out, const uint8_t *p) {
    write_steps(d, b, out, p);
}
#endif

static void write_block(pag_deflate *d, bit_out *o, const uint8_t *data, size_t size, bool is_last) {
    const pag_block *b = (d->thorough != NULL) ? pag_thorough_block(d->thorough) : pag_steps_block(d->steps);
    choose_lengths(b->literal_freq, PAG_LITERAL_SYMBOLS, MOST_LITERAL_BITS, d->literal);
    choose_lengths(b->distance_freq, PAG_DISTANCE_SYMBOLS, MOST_DISTANCE_BITS, d->distance);
    d->literal[FIXED_SYMBOLS - 2].len = 0;
    d->literal[FIXED_SYMBOLS - 1].len = 0;
    code_head head;
    plan_head(d, &head);
    const uint64_t bits = head.bits + coded_bits(d, b);
    const uint64_t fixed = fixed_bits(b);
    if (stored_bits(o->count, size) <= ((bits < fixed) ? bits : fixed)) {
        write_stored(o, data, size, is_last);
        return;
    }
    if (bits >= fixed) {
        use_fixed(d);
        put(o, (is_last ? 1U : 0U) | 1U << 1U, 3);
        flush(o);
    } else {
        write_head(o, &head, is_last);
    }
    pag_prefix_assign_bits(d->literal, FIXED_SYMBOLS);
    pag_prefix_assign_bits(d->distance, PAG_DISTANCE_SYMBOLS);
#if PAG_X86
    if (pag_cpu_has_avx2()) {
        write_steps_avx2(d, b, o, data);
        return;
    }
#endif
    write_steps(d, b, o, data);
}

size_t pag_deflate_piece(pag_deflate *d, const pag_lines *lines, bool is_last, uint8_t *out) {
    bit_out o = {.to = out};
    if (d->thorough != NULL) {
        pag_thorough_begin(d->thorough, lines);
    } else {
        pag_steps_begin(d->steps, lines);
    }
    for (size_t start = 0; start < lines->size;) {
        const size_t end =
            (d->thorough != NULL) ? pag_thorough_find(d->thorough, start) : pag_steps_find(d->steps, start);
        write_block(d, &o, lines->bytes + start, end - start, is_last && end == lines->size);
        start = end;
    }
    if (is_last) {
        end_byte(&o);
    } else {
        write_stored(&o, lines->bytes, 0, false);
    }
    return (size_t)(o.to - out);
}
