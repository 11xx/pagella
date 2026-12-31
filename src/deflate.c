#include "deflate.h"

#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "little.h"
#include "prefix_code.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    KEY_BITS = 14,
    WAYS = 2, /* places that are kept for each key */
    LEAST_MATCH = 4,
    /* How long copies have to be to pay: of the pixel before, of the line above, of places near and far. */
    LEAST_LEFT = 5,
    LEAST_ABOVE = 8,
    LEAST_FAR = 6,
    NEAR = 64,
    LEAST_FILTERED = 12, /* of any place in a filtered row, whose bytes take few bits as they are */
    ENOUGH = 32, /* a copy of a neighbour that is this long is taken without a look at other places */
    REMEMBERED = 300, /* of copies up to this length, all pixels are remembered */
    PATIENCE = 100, /* places in vain, after which only neighbours are asked */
    LEAST_PATIENCE = 4, /* the same in filtered rows, where it grows as long as something is found */
    MOST_PATIENCE = 48,
    MORE_PATIENCE = 8,
    HURRY = 6, /* a step grows by one for each 1 << 6 places in vain */
    MOST_MATCH = 258,
    WINDOW = 32768,
    MOST_COPY = 1 << 16, /* that is found at once */
    SPARE_STEPS = 1024, /* more than a copy and all literals of a block that may join it can take */
    BLOCK_STEPS = 1 << 14,
    BLOCK_BYTES = 1 << 17,
    STORED = 65535,
    LITERAL_SYMBOLS = 286,
    DISTANCE_SYMBOLS = 30,
    LENGTH_SYMBOLS = 19,
    END_SYMBOL = 256,
    FIRST_LENGTH = 257,
    /* Four literals fit beside the seven bits that a flush may leave. */
    MOST_LITERAL_BITS = 14,
    MOST_DISTANCE_BITS = 15,
};

/* Literals, then a copy; a length of 0 is for the literals that end a block. */
typedef struct step {
    uint32_t literals;
    uint16_t length;
    uint16_t distance; /* less 1 */
} step;

typedef struct bit_out {
    uint64_t held;
    uint32_t count;
    uint8_t *to;
} bit_out;

struct pag_deflate {
    uint64_t *left, *above; /* a bit for each byte that equals the one a pixel or a line before */
    uint32_t places[1 << KEY_BITS][WAYS]; /* positions and 1, from newer to older */
    step steps[BLOCK_STEPS + 1];
    uint32_t step_count;
    uint32_t literal_freq[LITERAL_SYMBOLS];
    uint32_t more_freq[3][256]; /* of literals too: counting equal bytes in one place is slow */
    uint32_t distance_freq[DISTANCE_SYMBOLS];
    pag_prefix_code literal[LITERAL_SYMBOLS];
    pag_prefix_code distance[DISTANCE_SYMBOLS];
    uint8_t length_symbol[MOST_MATCH + 1]; /* less FIRST_LENGTH */
    uint8_t distance_symbol[512];
};

static const uint16_t length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_more[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                         33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                         1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

static uint32_t distance_more(uint32_t symbol) {
    return (symbol < 4U) ? 0U : (symbol >> 1U) - 1U;
}

static size_t mark_words(size_t size) {
    return size / 64U + 2U;
}

pag_deflate *pag_deflate_new(size_t most) {
    pag_deflate *d = malloc(sizeof *d);
    uint64_t *marks = malloc(mark_words(most) * 2U * sizeof *marks);
    if (d == NULL || marks == NULL) {
        free(d);
        free(marks);
        return NULL;
    }
    d->left = marks;
    d->above = marks + mark_words(most);
    d->step_count = 0;
    memset(d->literal_freq, 0, sizeof d->literal_freq);
    memset(d->more_freq, 0, sizeof d->more_freq);
    memset(d->distance_freq, 0, sizeof d->distance_freq);
    for (uint32_t s = 0; s < LITERAL_SYMBOLS - FIRST_LENGTH; ++s) {
        for (uint32_t v = 0; v < 1U << length_more[s] && length_base[s] + v <= MOST_MATCH; ++v) {
            d->length_symbol[length_base[s] + v] = (uint8_t)s;
        }
    }
    for (uint32_t s = 0; s < DISTANCE_SYMBOLS; ++s) {
        for (uint32_t v = 0; v < 1U << distance_more(s); ++v) {
            const uint32_t distance = distance_base[s] - 1U + v;
            d->distance_symbol[(distance < 256U) ? distance : 256U + (distance >> 7U)] = (uint8_t)s;
        }
    }
    return d;
}

void pag_deflate_free(pag_deflate *d) {
    if (d != NULL) {
        free(d->left);
        free(d);
    }
}

size_t pag_deflate_bound(size_t size) {
    /* A block is stored when its codes would take more. */
    return size + (size / BLOCK_STEPS + size / STORED + 2U) * 8U + 64U;
}

/* distance is less 1 */
static inline uint32_t symbol_of(const pag_deflate *d, uint32_t distance) {
    return d->distance_symbol[(distance < 256U) ? distance : 256U + (distance >> 7U)];
}

static inline uint64_t load(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return pag_little64(v);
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
    uint64_t leaves[LITERAL_SYMBOLS];
    uint64_t weight[LITERAL_SYMBOLS];
    uint16_t parent[2 * LITERAL_SYMBOLS];
    uint16_t depth[2 * LITERAL_SYMBOLS];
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
    uint8_t symbols[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
    uint8_t more[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
    uint32_t count, literals, distances, lengths;
    pag_prefix_code codes[LENGTH_SYMBOLS];
    uint64_t bits;
} code_head;

static const uint8_t length_order[LENGTH_SYMBOLS] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
static const uint8_t run_more[LENGTH_SYMBOLS] = {[16] = 2, [17] = 3, [18] = 7};

static void plan_head(const pag_deflate *d, code_head *h) {
    *h = (code_head){.literals = LITERAL_SYMBOLS, .distances = DISTANCE_SYMBOLS, .lengths = LENGTH_SYMBOLS};
    while (h->literals > FIRST_LENGTH && d->literal[h->literals - 1U].len == 0U) {
        h->literals -= 1U;
    }
    while (h->distances > 1U && d->distance[h->distances - 1U].len == 0U) {
        h->distances -= 1U;
    }
    uint8_t all[LITERAL_SYMBOLS + DISTANCE_SYMBOLS];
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
    put(o, h->literals - FIRST_LENGTH, 5);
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

static uint64_t coded_bits(const pag_deflate *d) {
    uint64_t bits = 0;
    for (uint32_t s = 0; s < LITERAL_SYMBOLS; ++s) {
        const uint32_t more = (s >= FIRST_LENGTH) ? length_more[s - FIRST_LENGTH] : 0U;
        bits += (uint64_t)d->literal_freq[s] * (d->literal[s].len + more);
    }
    for (uint32_t s = 0; s < DISTANCE_SYMBOLS; ++s) {
        bits += (uint64_t)d->distance_freq[s] * (d->distance[s].len + distance_more(s));
    }
    return bits;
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
    uint32_t length[MOST_MATCH + 1];
} out_tables;

static inline __attribute__((always_inline)) void write_steps(const pag_deflate *d, bit_out *out, const uint8_t *p) {
    out_tables t;
    for (uint32_t s = 0; s < 256U; ++s) {
        t.literal[s] = (uint32_t)d->literal[s].bits << 8U | d->literal[s].len;
    }
    for (uint32_t n = 3; n <= MOST_MATCH; ++n) {
        const uint32_t s = d->length_symbol[n];
        const pag_prefix_code c = d->literal[FIRST_LENGTH + s];
        t.length[n] = ((n - length_base[s]) << c.len | c.bits) << 8U | (uint32_t)(c.len + length_more[s]);
    }
    bit_out o = *out;
    for (uint32_t i = 0; i < d->step_count; ++i) {
        const step s = d->steps[i];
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
        const uint32_t symbol = symbol_of(d, s.distance);
        put(&o, t.length[s.length] >> 8U, t.length[s.length] & 255U);
        put(&o, d->distance[symbol].bits, d->distance[symbol].len);
        put(&o, s.distance + 1U - distance_base[symbol], distance_more(symbol));
        flush(&o);
        p += s.length;
    }
    put(&o, d->literal[END_SYMBOL].bits, d->literal[END_SYMBOL].len);
    flush(&o);
    *out = o;
}

#if PAG_X86
static PAG_AVX2 void write_steps_avx2(const pag_deflate *d, bit_out *out, const uint8_t *p) {
    write_steps(d, out, p);
}
#endif

static void write_block(pag_deflate *d, bit_out *o, const uint8_t *data, size_t size, bool is_last) {
    for (uint32_t i = 0; i < 256U; ++i) {
        d->literal_freq[i] += d->more_freq[0][i] + d->more_freq[1][i] + d->more_freq[2][i];
    }
    d->literal_freq[END_SYMBOL] = 1;
    choose_lengths(d->literal_freq, LITERAL_SYMBOLS, MOST_LITERAL_BITS, d->literal);
    choose_lengths(d->distance_freq, DISTANCE_SYMBOLS, MOST_DISTANCE_BITS, d->distance);
    code_head head;
    plan_head(d, &head);
    if ((head.bits + coded_bits(d)) / 8U >= size) {
        write_stored(o, data, size, is_last);
    } else {
        pag_prefix_assign_bits(d->literal, LITERAL_SYMBOLS);
        pag_prefix_assign_bits(d->distance, DISTANCE_SYMBOLS);
        write_head(o, &head, is_last);
#if PAG_X86
        if (pag_cpu_has_avx2()) {
            write_steps_avx2(d, o, data);
        } else {
            write_steps(d, o, data);
        }
#else
        write_steps(d, o, data);
#endif
    }
    memset(d->literal_freq, 0, sizeof d->literal_freq);
    memset(d->more_freq, 0, sizeof d->more_freq);
    memset(d->distance_freq, 0, sizeof d->distance_freq);
    d->step_count = 0;
}

/* Marks the bytes that equal those a distance before them. */
static void mark_slowly(uint64_t *bits, const uint8_t *p, size_t from, size_t size, size_t distance) {
    for (size_t i = from; i < size; i += 64U) {
        uint64_t word = 0;
        for (size_t k = 0; k < 64U && i + k < size; ++k) {
            if (i + k >= distance) {
                word |= (uint64_t)(p[i + k] == p[i + k - distance]) << k;
            }
        }
        bits[i / 64U] = word;
    }
}

#if PAG_X86
static PAG_AVX2 size_t mark_quickly(uint64_t *bits, const uint8_t *p, size_t from, size_t size, size_t distance) {
    for (; from + 64U <= size; from += 64U) {
        uint64_t word = 0;
        for (size_t k = 0; k < 64U; k += 32U) {
            const __m256i a = _mm256_loadu_si256((const __m256i *)(const void *)(p + from + k));
            const __m256i b = _mm256_loadu_si256((const __m256i *)(const void *)(p + from + k - distance));
            word |= (uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(a, b)) << k;
        }
        bits[from / 64U] = word;
    }
    return from;
}
#endif

static void mark(uint64_t *bits, const uint8_t *p, size_t size, size_t distance) {
    size_t done = (distance + 63U) & ~(size_t)63U;
    done = (done < size) ? done : size;
    mark_slowly(bits, p, 0, done, distance);
#if PAG_X86
    if (pag_cpu_has_avx2() && done < size) {
        done = mark_quickly(bits, p, done, size, distance);
    }
#endif
    if (done < size) {
        mark_slowly(bits, p, done, size, distance);
    }
    for (size_t w = (size + 63U) / 64U; w < mark_words(size); ++w) {
        bits[w] = 0;
    }
}

static inline size_t run_from(const uint64_t *bits, size_t i) {
    size_t w = i / 64U;
    const uint64_t word = ~bits[w] >> (i & 63U);
    if (word != 0U) {
        return (size_t)__builtin_ctzll(word);
    }
    size_t run = 64U - (i & 63U);
    while (bits[++w] == UINT64_MAX) {
        run += 64U;
    }
    return run + (size_t)__builtin_ctzll(~bits[w]);
}

static inline size_t match_length(const uint8_t *a, const uint8_t *b, size_t most) {
    size_t n = 0;
    for (; n + 8U <= most; n += 8U) {
        const uint64_t differs = load(a + n) ^ load(b + n);
        if (differs != 0U) {
            return n + ((size_t)__builtin_ctzll(differs) >> 3U);
        }
    }
    while (n < most && a[n] == b[n]) {
        n += 1U;
    }
    return n;
}

/* The first place from i on where so many marks follow each other, or a later one than end. */
static inline size_t next_run(const uint64_t *bits, size_t i, size_t end, int least) {
    size_t w = i / 64U;
    uint64_t keep = UINT64_MAX << (i & 63U);
    for (; w * 64U < end; ++w, keep = UINT64_MAX) {
        uint64_t word = bits[w];
        if (word == 0U) {
            continue;
        }
        const uint64_t behind = bits[w + 1U];
        uint64_t all = word;
        for (int k = 1; k < least; ++k) {
            all &= word >> k | behind << (64 - k);
        }
        all &= keep;
        if (all != 0U) {
            return w * 64U + (size_t)__builtin_ctzll(all);
        }
    }
    return end;
}

static inline void count_literals(pag_deflate *d, const uint8_t *p, size_t count) {
    size_t i = 0;
    for (; i + 8U <= count; i += 8U) {
        const uint64_t v = load(p + i);
        d->literal_freq[v & 255U] += 1U;
        d->more_freq[0][v >> 8U & 255U] += 1U;
        d->more_freq[1][v >> 16U & 255U] += 1U;
        d->more_freq[2][v >> 24U & 255U] += 1U;
        d->literal_freq[v >> 32U & 255U] += 1U;
        d->more_freq[0][v >> 40U & 255U] += 1U;
        d->more_freq[1][v >> 48U & 255U] += 1U;
        d->more_freq[2][v >> 56U] += 1U;
    }
    for (; i < count; ++i) {
        d->literal_freq[p[i]] += 1U;
    }
}

typedef struct search {
    pag_deflate *d;
    const uint8_t *p;
    size_t size;
    size_t line, step;
    size_t literal; /* where literals begin that no step has yet */
} search;

static inline void add_step(search *s, size_t at, size_t length, size_t distance) {
    pag_deflate *d = s->d;
    count_literals(d, s->p + s->literal, at - s->literal);
    size_t literals = at - s->literal;
    while (length > 0U) {
        const size_t part = (length <= MOST_MATCH) ? length : (length - MOST_MATCH < 3U) ? MOST_MATCH - 3U : MOST_MATCH;
        size_t from = distance;
        /* Far copies often cross flat areas, where the pixel before is much cheaper to name. */
        if (part == MOST_MATCH && distance != s->step && run_from(d->left, at) >= part) {
            from = s->step;
        }
        d->steps[d->step_count++] =
            (step){.literals = (uint32_t)literals, .length = (uint16_t)part, .distance = (uint16_t)(from - 1U)};
        d->literal_freq[FIRST_LENGTH + d->length_symbol[part]] += 1U;
        d->distance_freq[symbol_of(d, (uint32_t)from - 1U)] += 1U;
        literals = 0;
        length -= part;
        at += part;
    }
    s->literal = at;
}

/* Filtered rows are looked up by eight bytes, others by four. */
static inline uint32_t key_of(uint64_t v, bool is_filtered) {
    return (uint32_t)((v << (is_filtered ? 0 : 32)) * UINT64_C(0x9E3779B97F4A7C15) >> (64 - KEY_BITS));
}

/* The best copy of a place that is kept for the first bytes at this one, which is kept too. */
static inline size_t find_kept(search *s, size_t at, size_t most, bool is_filtered, size_t *distance) {
    uint32_t *places = s->d->places[key_of(load(s->p + at), is_filtered)];
    size_t best = 0;
    for (int k = 0; k < WAYS; ++k) {
        const size_t place = places[k];
        if (place == 0U || at - place >= WINDOW) { /* nor this one, if it has been kept before */
            break;
        }
        const size_t n = match_length(s->p + at, s->p + place - 1U, most);
        if (n > best) {
            best = n;
            *distance = at + 1U - place;
        }
    }
    places[1] = places[0];
    places[0] = (uint32_t)at + 1U;
    return best;
}

/* Keeps the pixels of a copy. */
static inline void keep_places(search *s, size_t at, size_t length, bool is_filtered) {
    for (size_t k = s->step; k < length && at + k + 8U < s->size; k += s->step) {
        uint32_t *places = s->d->places[key_of(load(s->p + at + k), is_filtered)];
        places[1] = places[0];
        places[0] = (uint32_t)(at + k) + 1U;
    }
}

typedef struct copy {
    size_t length, distance;
} copy;

/* The better one of the two neighbours; no length when neither pays. */
static inline copy ask_neighbours(const search *s, size_t at) {
    const size_t left = run_from(s->d->left, at);
    const size_t above = (s->line <= WINDOW) ? run_from(s->d->above, at) : 0U;
    if (above > left && above >= LEAST_ABOVE) {
        return (copy){above, s->line};
    }
    return (left >= LEAST_LEFT) ? (copy){left, s->step} : (copy){0};
}

static inline __attribute__((always_inline)) size_t find_steps(search *s, size_t at, size_t end) {
    pag_deflate *d = s->d;
    size_t misses = 0;
    size_t row_end = at;
    size_t patience = LEAST_PATIENCE;
    bool is_filtered = false;
    while (at < end && d->step_count + SPARE_STEPS < BLOCK_STEPS) {
        if (s->size - at < 8U) {
            return end;
        }
        if (at >= row_end) {
            const size_t row = at / s->line * s->line;
            row_end = row + s->line;
            is_filtered = s->p[row] != 0U;
        }
        const bool only_neighbours = misses >= (is_filtered ? patience : PATIENCE);
        if (only_neighbours) {
            const size_t stop = (row_end < end) ? row_end : end;
            const size_t left = next_run(d->left, at, stop, LEAST_LEFT);
            at = (s->line <= WINDOW) ? next_run(d->above, at, left, LEAST_ABOVE) : left;
            patience -= (is_filtered && patience > LEAST_PATIENCE && misses != SIZE_MAX) ? patience / 4U : 0U;
            misses = SIZE_MAX;
            if (at >= stop) {
                at = stop;
                continue;
            }
        }
        const size_t most = (end - at < MOST_COPY) ? end - at : MOST_COPY;
        copy best = ask_neighbours(s, at);
        if (!only_neighbours && best.length < ENOUGH) {
            copy far = {0};
            far.length = find_kept(s, at, most, is_filtered, &far.distance);
            const size_t least = is_filtered ? LEAST_FILTERED : (far.distance <= NEAR) ? LEAST_MATCH : LEAST_FAR;
            /* One pixel back is the cheapest distance to name. */
            const size_t more = (best.length != 0U && best.distance == s->step) ? 3U : 0U;
            if (far.length >= least && far.length > best.length + more) {
                best = far;
                patience += (is_filtered && patience < MOST_PATIENCE) ? MORE_PATIENCE : 0U;
            }
        }
        best.length = (best.length < most) ? best.length : most;
        if (best.length < LEAST_MATCH) {
            at += (is_filtered ? s->step : 1U) + (only_neighbours ? 0U : misses++ >> HURRY);
            continue;
        }
        if (!only_neighbours && best.length < ENOUGH && best.distance != s->step && most > 2U * ENOUGH) {
            copy next = {0}; /* that of the byte behind may be longer */
            next.length = find_kept(s, at + 1U, most - 1U, is_filtered, &next.distance);
            if (next.length > best.length) {
                best = next;
                at += 1U;
            }
        }
        misses = 0;
        while (at > s->literal && at > best.distance && s->p[at - 1U] == s->p[at - 1U - best.distance]) {
            at -= 1U;
            best.length += 1U;
        }
        add_step(s, at, best.length, best.distance);
        if (best.length < REMEMBERED) {
            keep_places(s, at, best.length, is_filtered);
        }
        at += best.length;
    }
    return (at < end) ? at : end;
}

#if PAG_X86
static PAG_AVX2 size_t find_steps_avx2(search *s, size_t at, size_t end) {
    return find_steps(s, at, end);
}
#endif

size_t pag_deflate_piece(pag_deflate *d, const pag_lines *lines, bool is_last, uint8_t *out) {
    const uint8_t *p = lines->bytes;
    const size_t size = lines->size;
    mark(d->left, p, size, lines->step);
    mark(d->above, p, size, lines->line);
    memset(d->places, 0, sizeof d->places);
    search s = {.d = d, .p = p, .size = size, .line = lines->line, .step = lines->step};
    bit_out o = {.to = out};
    for (size_t start = 0; start < size;) {
        const size_t end = (size - start < BLOCK_BYTES) ? size : start + BLOCK_BYTES;
        s.literal = start;
        size_t at = start;
#if PAG_X86
        if (pag_cpu_has_avx2()) {
            at = find_steps_avx2(&s, at, end);
        } else {
            at = find_steps(&s, at, end);
        }
#else
        at = find_steps(&s, at, end);
#endif
        count_literals(d, p + s.literal, at - s.literal);
        d->steps[d->step_count++] = (step){.literals = (uint32_t)(at - s.literal)};
        write_block(d, &o, p + start, at - start, is_last && at == size);
        start = at;
    }
    if (is_last) {
        end_byte(&o);
    } else {
        write_stored(&o, p, 0, false);
    }
    return (size_t)(o.to - out);
}
