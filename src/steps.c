#include "steps.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "little.h"
#include "prefix_code.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    WINDOW = 32768,
    MOST_STEP = 8, /* bytes of a pixel */
    AT_ONCE = 16, /* bytes that are compared at once */
    TAKEN = 12, /* a copy of this length is taken without weighing it */
    WAYS = 2, /* places that are kept for two pixels */
    MOST_KEY_BITS = 12,
    LEAST_KEY_BITS = 8,
    REMEMBERED = 300, /* of copies up to this length, all pixels are remembered */
    MOST_COPY = 1 << 16, /* that is found at once */
    BLOCK_SYMBOLS = 20000, /* literals and symbols of copies, after which a block ends */
    BLOCK_STEPS = 1 << 15,
    STRETCH = 1024, /* bytes that are weighed together */
    SPARE_STEPS = STRETCH / 3 + MOST_COPY / 255 + 2, /* most that a stretch and a copy behind it can take */
    CANDIDATES = 3 + WAYS,
    FEW_CANDIDATES = 3, /* for filtered rows, whose copies are few and short */
    COPIED = 4, /* bits for each byte that a taken copy is thought to save */
    WORTH = 12, /* a search has to save one part in so many, */
    MOST_VAIN = 15, /* or up to so many stretches are passed without one */

    /* Prices are sixteenths of a bit. */
    BIT = 16,
    LEAST_PRICE = BIT,
    MOST_PRICE = 14 * BIT,
    NEVER = 1 << 20,
    SOME_NEAR_SYMBOL = 9, /* stands for all distances up to PRICED_ALIKE, */
    NEXT_NEAR_SYMBOL = 12, /* and this one for as many behind them */
    FAR = 4096, /* stands for the distances of most copies that are no neighbours */
    DEAR = 4, /* by one part in so many */
    PRICED_ALIKE = 64, /* so many distances next to each other */
    PRICES = (1 << 16) / PRICED_ALIKE,
    SETTLED = 256, /* steps after which prices are made anew */
    FEW = 2, /* copies of each length that filtered rows are thought to begin with */
    KNOWN = 1024, /* what a block passes on to the next counts as so many symbols */

    /* The best way to a byte: its price above, then the copy that comes last on it. */
    PRICE_AT = 40,
    END_AT = 24, /* where that copy ends, from the start of the stretch */
    LENGTH_AT = 16, /* 0 without a copy */
};

#define NOWHERE UINT64_MAX
#define PRICE_ONLY (UINT64_MAX << PRICE_AT)

struct pag_steps {
    pag_block block;
    pag_step *list;
    uint32_t room;
    uint32_t more_freq[3][256]; /* of literals too: counting equal bytes in one place is slow */
    uint32_t known_literal[PAG_LITERAL_SYMBOLS]; /* counts of earlier blocks, made smaller */
    uint32_t known_distance[PAG_DISTANCE_SYMBOLS];
    pag_lines lines;
    size_t literals; /* that no step has yet */
    size_t all_literals; /* of the block */
    uint32_t priced; /* steps when the prices were made */
    uint32_t key_bits;
    uint32_t least; /* bytes of a copy from far away that may be cheaper than literals */
    bool is_filtered; /* most rows of the piece */
    uint32_t vain; /* stretches to pass without a search after the next one that gains little */
    uint64_t literal_price[256];
    uint64_t length_price[AT_ONCE + 1]; /* and what the length adds to the end and length of a way */
    uint64_t distance_price[PAG_DISTANCE_SYMBOLS];
    uint64_t far_price[PRICES]; /* nearly the same, from the upper bits of a distance less 1 */
    uint64_t way[STRETCH + 3 * AT_ONCE];
    uint16_t one[1 << MOST_KEY_BITS]; /* the last place of each pixel, without its upper bits */
    uint32_t two[1 << MOST_KEY_BITS]; /* the last two of each pair of pixels, the newer one lowest */
};

const uint16_t pag_length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t pag_length_more[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                   2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t pag_distance_base[] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                      33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                      1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

pag_steps *pag_steps_new(size_t most) {
    pag_steps *s = malloc(sizeof *s);
    const size_t room = most / 3U + SPARE_STEPS + 1U;
    if (s != NULL) {
        for (uint32_t i = 0; i < PRICES; ++i) {
            s->far_price[i] = (uint64_t)NEVER << PRICE_AT; /* those behind the window stay so */
        }
        s->room = (room < BLOCK_STEPS) ? (uint32_t)room : BLOCK_STEPS;
        s->list = malloc(s->room * sizeof *s->list);
        if (s->list == NULL) {
            free(s);
            return NULL;
        }
    }
    return s;
}

void pag_steps_free(pag_steps *s) {
    if (s != NULL) {
        free(s->list);
        free(s);
    }
}

const pag_block *pag_steps_block(const pag_steps *s) {
    return &s->block;
}

static void clear_block(pag_steps *s) {
    s->block = (pag_block){.steps = s->list};
    memset(s->more_freq, 0, sizeof s->more_freq);
    s->priced = 0;
    s->literals = 0;
    s->all_literals = 0;
}

static bool is_mostly_filtered(const pag_lines *l) {
    size_t filtered = 0;
    size_t rows = 0;
    for (size_t at = 0; at < l->size; at += l->line) {
        filtered += (l->bytes[at] != 0U) ? 1U : 0U;
        rows += 1U;
    }
    return 2U * filtered > rows;
}

/*
 * What pieces begin with, roughly. Filtered rows are small numbers with hardly any copies. If those looked cheap there,
 * they would be used and so stay cheap, which takes long and saves nothing.
 */
static void guess_counts(pag_steps *s) {
    const bool is_filtered = s->is_filtered;
    for (uint32_t i = 0; i < PAG_END_SYMBOL; ++i) {
        const uint32_t size = (i < 128U) ? i : 256U - i;
        s->known_literal[i] = is_filtered ? 1U + 256U / (4U + size) : 4U;
    }
    for (uint32_t i = PAG_END_SYMBOL; i < PAG_LITERAL_SYMBOLS; ++i) {
        s->known_literal[i] = is_filtered ? FEW : (i < PAG_FIRST_LENGTH + 8U) ? 40U : 16U;
    }
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        s->known_distance[i] = 8;
    }
    s->known_literal[PAG_LITERAL_SYMBOLS - 1] = is_filtered ? FEW : 60;
    s->known_distance[0] = 50;
    s->known_distance[2] = 100;
}

void pag_steps_begin(pag_steps *s, const pag_lines *lines) {
    s->lines = *lines;
    s->key_bits = LEAST_KEY_BITS;
    while (s->key_bits < MOST_KEY_BITS && lines->size >> s->key_bits > 8U) {
        s->key_bits += 1U;
    }
    memset(s->one, 0, sizeof *s->one << s->key_bits);
    memset(s->two, 0, sizeof *s->two << s->key_bits);
    s->vain = 0;
    s->is_filtered = is_mostly_filtered(lines);
    guess_counts(s);
    clear_block(s);
}

static inline uint64_t load(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return pag_little64(v);
}

/* The eight bytes from here on, with zeros behind the end. */
static inline uint64_t load_within(const pag_lines *l, size_t at) {
    const uint64_t v = load(l->bytes + at);
    const size_t left = l->size - at;
    return (left >= 8U) ? v : v & ((UINT64_C(1) << 8U * left) - 1U);
}

static inline void count_literals(pag_steps *s, const uint8_t *p, size_t count) {
    uint32_t *freq = s->block.literal_freq;
    size_t i = 0;
    s->all_literals += count;
    for (; i + 8U <= count; i += 8U) {
        const uint64_t v = load(p + i);
        freq[v & 255U] += 1U;
        s->more_freq[0][v >> 8U & 255U] += 1U;
        s->more_freq[1][v >> 16U & 255U] += 1U;
        s->more_freq[2][v >> 24U & 255U] += 1U;
        freq[v >> 32U & 255U] += 1U;
        s->more_freq[0][v >> 40U & 255U] += 1U;
        s->more_freq[1][v >> 48U & 255U] += 1U;
        s->more_freq[2][v >> 56U] += 1U;
    }
    for (; i < count; ++i) {
        freq[p[i]] += 1U;
    }
}

static inline uint32_t literal_count(const pag_steps *s, uint32_t i) {
    return s->block.literal_freq[i] + ((i < 256U) ? s->more_freq[0][i] + s->more_freq[1][i] + s->more_freq[2][i] : 0U);
}

/* What symbols will take that come so often. */
static inline void price_all(const uint32_t *freq, uint32_t count, uint32_t total, int32_t *prices) {
    const int32_t all = pag_logarithm(2U * total);
    for (uint32_t i = 0; i < count; ++i) {
        int32_t bits = all - pag_logarithm(2U * freq[i] + ((freq[i] == 0U) ? 1U : 0U));
        bits = (bits < LEAST_PRICE) ? LEAST_PRICE : bits;
        prices[i] = (bits > MOST_PRICE) ? MOST_PRICE : bits;
    }
}

/* From how many bytes on a copy from far away can be cheaper than literals, which are thought to be a bit dear. */
static uint32_t least_length(const pag_steps *s, uint64_t literals, uint64_t count) {
    const uint64_t far = s->far_price[FAR / PRICED_ALIKE] >> PRICE_AT;
    uint32_t n = 3;
    while (n < 8U && ((s->length_price[n] >> PRICE_AT) + far) * DEAR * count > n * literals * (DEAR + 1U)) {
        ++n;
    }
    return n;
}

static __attribute__((noinline)) void make_prices(pag_steps *s) {
    uint32_t freq[PAG_LITERAL_SYMBOLS];
    int32_t prices[PAG_LITERAL_SYMBOLS];
    uint32_t total = 0;
    for (uint32_t i = 0; i < PAG_LITERAL_SYMBOLS; ++i) {
        freq[i] = s->known_literal[i] + s->block.literal_freq[i];
    }
    for (uint32_t i = 0; i < 256U; ++i) {
        freq[i] += s->more_freq[0][i] + s->more_freq[1][i] + s->more_freq[2][i];
    }
    for (uint32_t i = 0; i < PAG_LITERAL_SYMBOLS; ++i) {
        total += freq[i];
    }
    price_all(freq, PAG_LITERAL_SYMBOLS, total, prices);
    uint64_t literals = 0;
    uint64_t count = 1;
    for (uint32_t i = 0; i < 256U; ++i) {
        literals += (uint64_t)freq[i] * (uint32_t)prices[i];
        count += freq[i];
        s->literal_price[i] = (uint64_t)(uint32_t)prices[i] << PRICE_AT;
    }
    for (uint32_t n = 0; n <= AT_ONCE; ++n) {
        const uint32_t symbol = (n < 3U) ? 0U : pag_length_symbol(n);
        const uint32_t bits = (uint32_t)prices[PAG_FIRST_LENGTH + symbol] + BIT * pag_length_more[symbol];
        const uint64_t copy_end = (uint64_t)n << END_AT | n << LENGTH_AT;
        s->length_price[n] = (uint64_t)((n < 3U) ? NEVER : bits) << PRICE_AT | copy_end;
    }
    total = 0;
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        freq[i] = s->known_distance[i] + s->block.distance_freq[i];
        total += freq[i];
    }
    price_all(freq, PAG_DISTANCE_SYMBOLS, total, prices);
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        s->distance_price[i] = (uint64_t)((uint32_t)prices[i] + BIT * pag_distance_more(i)) << PRICE_AT;
    }
    s->far_price[0] = s->distance_price[SOME_NEAR_SYMBOL];
    s->far_price[1] = s->distance_price[NEXT_NEAR_SYMBOL];
    for (uint32_t i = NEXT_NEAR_SYMBOL + 2U; i < PAG_DISTANCE_SYMBOLS; ++i) {
        const uint32_t first = (pag_distance_base[i] - 1U) / PRICED_ALIKE;
        const uint32_t end = first + (1U << pag_distance_more(i)) / PRICED_ALIKE;
        for (uint32_t k = first; k < end; ++k) {
            s->far_price[k] = s->distance_price[i];
        }
    }
    s->least = least_length(s, literals, count);
    s->priced = s->block.count;
}

/* Passes counts on to the next block. */
static void pass_on(uint32_t *known, const uint32_t *freq, uint32_t symbols, uint32_t weight) {
    uint64_t total = 1;
    for (uint32_t i = 0; i < symbols; ++i) {
        known[i] += freq[i];
        total += known[i];
    }
    for (uint32_t i = 0; i < symbols; ++i) {
        known[i] = (uint32_t)((uint64_t)known[i] * weight / total);
    }
}

/* How many of the first sixteen bytes are equal. */
static inline uint32_t same_bytes(const uint8_t *a, const uint8_t *b) {
#if PAG_X86
    const __m128i x = _mm_loadu_si128((const __m128i *)(const void *)a);
    const __m128i y = _mm_loadu_si128((const __m128i *)(const void *)b);
    return (uint32_t)__builtin_ctz(~(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(x, y)));
#else
    const uint64_t low = load(a) ^ load(b);
    const uint64_t high = load(a + 8) ^ load(b + 8);
    return (low != 0U)    ? (uint32_t)__builtin_ctzll(low) >> 3U
           : (high != 0U) ? 8U + ((uint32_t)__builtin_ctzll(high) >> 3U)
                          : 16U;
#endif
}

#if PAG_X86
/* Passes equal bytes, 64 at a time. */
static PAG_AVX2 size_t extend_avx2(const uint8_t *a, const uint8_t *b, size_t n, size_t most) {
    for (; n + 64U <= most; n += 64U) {
        const __m256i a0 = _mm256_loadu_si256((const __m256i *)(const void *)(a + n));
        const __m256i a1 = _mm256_loadu_si256((const __m256i *)(const void *)(a + n + 32));
        const __m256i b0 = _mm256_loadu_si256((const __m256i *)(const void *)(b + n));
        const __m256i b1 = _mm256_loadu_si256((const __m256i *)(const void *)(b + n + 32));
        const __m256i equal = _mm256_and_si256(_mm256_cmpeq_epi8(a0, b0), _mm256_cmpeq_epi8(a1, b1));
        if (_mm256_movemask_epi8(equal) != -1) {
            break;
        }
    }
    return n;
}
#endif

/* Goes on from n equal bytes to the first that differs, or to most. Few copies are long. */
static inline __attribute__((always_inline)) size_t extend(const uint8_t *a, const uint8_t *b, size_t n, size_t most) {
    while (n < most) {
        const uint32_t more = same_bytes(a + n, b + n);
        n += more;
        if (more < AT_ONCE) {
            break;
        }
#if PAG_X86
        if (n >= 4U * AT_ONCE && n + 64U <= most && pag_cpu_has_avx2()) {
            n = extend_avx2(a, b, n, most);
        }
#endif
    }
    return (n < most) ? n : most;
}

typedef struct copy {
    size_t length, distance;
} copy;

static inline void add_step(pag_steps *s, size_t length, size_t distance) {
    pag_block *b = &s->block;
    s->list[b->count++] = (pag_step){
        .literals = (uint32_t)s->literals,
        .length = (uint16_t)length,
        .distance = (uint16_t)(distance - 1U),
    };
    s->literals = 0;
    b->literal_freq[PAG_FIRST_LENGTH + pag_length_symbol((uint32_t)length)] += 1U;
    b->distance_freq[pag_distance_symbol((uint32_t)distance - 1U)] += 1U;
}

/* Adds a copy of any length. */
static void add_copy(pag_steps *s, size_t at, copy c) {
    const uint8_t *p = s->lines.bytes;
    const size_t step = s->lines.step;
    size_t same = at; /* the bytes before this one equal the pixel in front of them */
    while (c.length > 0U) {
        const bool leaves_few = c.length > PAG_MOST_MATCH && c.length - PAG_MOST_MATCH < 3U;
        const size_t part = (c.length <= PAG_MOST_MATCH) ? c.length : PAG_MOST_MATCH - (leaves_few ? 3U : 0U);
        size_t distance = c.distance;
        /* Long copies often cross flat areas, where the pixel before is much cheaper to name. */
        if (part == PAG_MOST_MATCH && distance != step && at >= step) {
            same = (same > at) ? same : at;
            same = at + extend(p + at, p + at - step, same - at, part);
            distance = (same == at + part) ? step : distance;
        }
        add_step(s, part, distance);
        c.length -= part;
        at += part;
    }
}

/* Adds the steps of the best way through a stretch. */
static void add_way(pag_steps *s, size_t from, size_t to) {
    pag_block *b = &s->block;
    const uint8_t *p = s->lines.bytes + from;
    pag_step *list = s->list + b->count;
    uint32_t count = 0;
    size_t at = to - from;
    uint32_t behind = 0; /* literals behind the copy that is next */
    uint32_t tail = 0;
    for (;;) {
        const uint64_t way = s->way[at];
        const uint32_t length = way >> LENGTH_AT & 255U;
        const size_t end = (length != 0U) ? (way >> END_AT & 0xFFFFU) : 0U;
        behind = (uint32_t)(at - end);
        count_literals(s, p + end, behind);
        if (count == 0U) {
            tail = behind;
        } else {
            list[count - 1U].literals = behind;
        }
        if (length == 0U) {
            break;
        }
        const uint32_t distance = way & 0xFFFFU;
        list[count++] = (pag_step){.length = (uint16_t)length, .distance = (uint16_t)distance};
        b->literal_freq[PAG_FIRST_LENGTH + pag_length_symbol(length)] += 1U;
        b->distance_freq[pag_distance_symbol(distance)] += 1U;
        at = end - length;
    }
    if (count == 0U) {
        s->literals += tail;
        return;
    }
    list[count - 1U].literals += (uint32_t)s->literals;
    s->literals = tail;
    for (uint32_t i = 0, k = count - 1U; i < k; ++i, --k) {
        const pag_step swapped = list[i];
        list[i] = list[k];
        list[k] = swapped;
    }
    b->count += count;
}

/* Keys of the first pixel, or of three bytes at least, and of the first two as far as they fit into eight bytes. */
static inline uint32_t key_of_one(const pag_steps *s, uint64_t v, size_t step) {
    const uint32_t shift = 64U - 8U * (uint32_t)((step < 3U) ? 2U + step : step);
    return (uint32_t)((v << shift) * UINT64_C(0x9E3779B97F4A7C15) >> (64U - s->key_bits));
}

static inline uint32_t key_of_two(const pag_steps *s, uint64_t v, size_t step) {
    return (uint32_t)((v << ((step == 3U) ? 16U : 0U)) * UINT64_C(0x9E3779B97F4A7C15) >> (64U - s->key_bits));
}

/* Places where the first bytes stood before, by their distances: left, above, those of the pair and the last one. */
typedef struct candidates {
    uint32_t distance[CANDIDATES], length[CANDIDATES];
} candidates;

/* The longest one; the first of those that are equally long. */
static copy longest_of(const candidates *c, int many, const uint8_t *p, size_t most) {
    copy best = {0};
    for (int k = 0; k < many; ++k) {
        const uint8_t *from = p - c->distance[k];
        size_t n = (c->distance[k] - 1U < WINDOW) ? c->length[k] : 0U;
        if (n == AT_ONCE && best.length >= AT_ONCE) { /* has it a chance to be longer? */
            const size_t back = best.length + 1U - AT_ONCE;
            n = (best.length < most && same_bytes(p + back, from + back) == AT_ONCE) ? n : 0U;
        }
        if (n == AT_ONCE) {
            n = extend(p, from, n, most);
        }
        if (n > best.length) {
            best = (copy){.length = n, .distance = c->distance[k]};
        }
    }
    return best;
}

/* The two copies whose distance is always the same, and what those cost. */
typedef struct neighbours {
    uint32_t left, above; /* the same where there is none above */
    uint64_t left_price, above_price;
} neighbours;

static inline uint64_t neighbour_price(const pag_steps *s, uint32_t distance) {
    return s->distance_price[pag_distance_symbol(distance - 1U)] + distance - 1U;
}

/* Those of 0 and beyond the window, too, which cost more than any way. */
static inline uint64_t far_price(const pag_steps *s, uint32_t distance) {
    const uint32_t less = (distance - 1U) & 0xFFFFU;
    return s->far_price[less / PRICED_ALIKE] + less;
}

static inline neighbours neighbours_of(const pag_steps *s, size_t at) {
    const pag_lines *l = &s->lines;
    neighbours n = {.left = (uint32_t)l->step};
    n.above = (at >= l->line && l->line <= WINDOW) ? (uint32_t)l->line : n.left;
    n.left_price = neighbour_price(s, n.left);
    n.above_price = neighbour_price(s, n.above);
    return n;
}

/* Looks up where this pixel and the one behind it stood before, and remembers the place. */
static inline __attribute__((always_inline)) void look_up(pag_steps *s, const neighbours *near, uint64_t v, size_t at,
                                                          candidates *c, size_t step, int many) {
    uint32_t *two = &s->two[key_of_two(s, v, step)];
    uint32_t places = *two;
    c->distance[0] = near->left;
    c->distance[1] = near->above;
    for (int k = 2; k < 2 + WAYS && k < many; ++k, places >>= 16U) {
        c->distance[k] = (uint16_t)(at - places);
    }
    *two = *two << 16U | (uint16_t)at;
    if (many == CANDIDATES) {
        uint16_t *one = &s->one[key_of_one(s, v, step)];
        c->distance[CANDIDATES - 1] = (uint16_t)(at - *one);
        *one = (uint16_t)at;
    }
}

/*
 * Compares the first bytes with those of all candidates. Gives the length of the longest copy, up to AT_ONCE, or 0 when
 * none can pay: they need three bytes from the neighbours, whose distances are cheap, and s->least from further away.
 */
static inline __attribute__((always_inline)) uint32_t compare(const pag_steps *s, const uint8_t *p, uint32_t most,
                                                              candidates *c, int many) {
    uint32_t longest = 0;
    uint32_t may_pay = 0;
    for (int k = 0; k < many; ++k) {
        uint32_t n = same_bytes(p, p - c->distance[k]);
        n = (n < most) ? n : most;
        c->length[k] = n;
        longest = (n > longest) ? n : longest;
        may_pay |= (uint32_t)(n >= ((k < 2) ? 3U : s->least));
    }
    return (may_pay != 0U) ? longest : 0U;
}

/* Weighs all copies that begin here. way is that of the first byte; base is its price and where it stands. */
static inline __attribute__((always_inline)) void weigh(const pag_steps *s, const neighbours *near, uint64_t *way,
                                                        uint64_t base, const candidates *c, int many) {
    for (int k = 0; k < many; ++k) {
        const uint32_t n = c->length[k];
        const uint64_t bits = (k == 0) ? near->left_price : (k == 1) ? near->above_price : far_price(s, c->distance[k]);
        const uint64_t new = base + s->length_price[n] + bits;
        way[n] = (new < way[n]) ? new : way[n];
    }
}

/* Where the search stands: the next pixel begins at next, and the row ends at row_end. */
typedef struct cursor {
    size_t at, next, row_end;
} cursor;

static inline __attribute__((always_inline)) void move_to(cursor *c, size_t at, size_t line, size_t step) {
    if (at >= c->row_end) {
        c->row_end += ((uint32_t)(at - c->row_end) / (uint32_t)line + 1U) * line;
    }
    const uint32_t x = (uint32_t)(at + line - c->row_end); /* the byte of the filter is a pixel of its own */
    c->at = at;
    c->next = (x == 0U) ? at + 1U : at + step - (x - 1U) % (uint32_t)step;
}

/* Remembers the pixels in a copy, from the first one on that begins in it. */
static inline __attribute__((always_inline)) void keep_places(pag_steps *s, size_t at, size_t end, size_t step,
                                                              int many) {
    for (; at < end; at += step) {
        const uint64_t v = load_within(&s->lines, at);
        if (many == CANDIDATES) {
            s->one[key_of_one(s, v, step)] = (uint16_t)at;
        }
        uint32_t *two = &s->two[key_of_two(s, v, step)];
        *two = *two << 16U | (uint16_t)at;
    }
}

/*
 * Goes on by some bytes, with literals that take the place of what is more expensive. Gives the best way there. Where
 * no copy ends, what stands in the ways means nothing.
 */
static inline __attribute__((always_inline)) uint64_t pass_bytes(const pag_steps *s, const uint8_t *p, size_t count,
                                                                 uint64_t *way, uint64_t now, uint64_t *plain,
                                                                 bool is_reached) {
    uint64_t literals = 0;
    for (size_t k = 0; k < count; ++k) {
        const uint64_t literal = s->literal_price[p[k]];
        way[k] = now;
        literals += literal;
        now += literal;
        now = (is_reached && way[k + 1U] < now) ? way[k + 1U] : now;
    }
    *plain += literals;
    return now;
}

static inline __attribute__((always_inline)) uint64_t pass_pixel(const pag_steps *s, cursor *c, size_t limit,
                                                                 uint64_t *way, uint64_t now, uint64_t *plain,
                                                                 bool is_reached, size_t step) {
    const uint8_t *p = s->lines.bytes + c->at;
    const size_t stop = (c->next < limit) ? c->next : limit;
    const size_t count = stop - c->at;
    c->at = stop;
    return pass_bytes(s, p, (count == step) ? step : count, way, now, plain, is_reached);
}

/* Makes ways from here on that lead nowhere. */
static inline __attribute__((always_inline)) size_t clean_ways(uint64_t *way, size_t from, size_t end) {
    for (; from <= end; from += 8U) {
        for (int k = 0; k < 8; ++k) {
            way[from + (size_t)k] = NOWHERE;
        }
    }
    return from;
}

/*
 * Finds the cheapest way from here through up to STRETCH bytes, or to a long copy, which is taken. Every byte is
 * reached by a literal, and by the copies that end before it.
 */
static inline __attribute__((always_inline)) void pass_stretch(pag_steps *s, cursor *c, size_t step, int many) {
    const pag_lines *l = &s->lines;
    const uint8_t *p = l->bytes;
    const size_t from = c->at;
    /* The first pixel has none to its left, and the first row none above. */
    const size_t part = (from == 0U) ? 1U + step : (from < l->line) ? l->line - from : STRETCH;
    const size_t most = (part < STRETCH) ? part : STRETCH;
    const size_t limit = (l->size - from < most) ? l->size : from + most;
    const neighbours near = neighbours_of(s, from);
    uint64_t *way = s->way;
    size_t clean = 1; /* up to here, ways are those of copies or lead nowhere */
    size_t reach = 0; /* where the copy ends that goes furthest */
    uint64_t now = 0;
    uint64_t plain = 0; /* the price of literals alone */
    copy taken = {0};
    while (c->at < limit) {
        const size_t i = c->at - from;
        candidates found;
        look_up(s, &near, load_within(l, c->at), c->at, &found, step, many);
        const size_t left = l->size - c->at;
        const uint8_t *here = p + c->at;
        const uint32_t longest = (from == 0U)       ? 0U
                                 : (left < AT_ONCE) ? compare(s, here, (uint32_t)left, &found, many)
                                                    : compare(s, here, AT_ONCE, &found, many);
        if (longest >= TAKEN) {
            taken = longest_of(&found, many, here, (left < MOST_COPY) ? left : MOST_COPY);
            if (taken.length >= TAKEN) {
                break;
            }
            taken = (copy){0};
        }
        if (longest != 0U) {
            clean = clean_ways(way, (clean > i) ? clean : i + 1U, i + AT_ONCE + MOST_STEP);
            weigh(s, &near, way + i, (now & PRICE_ONLY) | (uint64_t)i << END_AT, &found, many);
            reach = (i + longest > reach) ? i + longest : reach;
        }
        now = pass_pixel(s, c, limit, way + i, now, &plain, i < reach, step);
        if (c->at == c->row_end) {
            c->row_end += l->line;
            c->next += 1U;
        } else if (c->at == c->next) {
            c->next += step;
        }
    }
    size_t at = c->at;
    way[at - from] = now;
    const uint64_t copied = (uint64_t)(taken.length * COPIED * BIT) << PRICE_AT;
    const uint64_t saved = plain - (now & PRICE_ONLY) + copied;
    s->vain = (saved >= plain / WORTH) ? 0U : (s->vain < MOST_VAIN) ? 2U * s->vain + 1U : MOST_VAIN;
    if (taken.length == 0U) {
        add_way(s, from, at);
        return;
    }
    const size_t end = at + taken.length;
    while (at > from && at > taken.distance && p[at - 1U] == p[at - 1U - taken.distance]) {
        at -= 1U;
    }
    add_way(s, from, at);
    if (taken.distance == step && end - c->next > 4U * step) { /* only the last of equal pixels tell something new */
        c->next += ((end - c->next) / step - 3U) * step;
    }
    if (taken.distance == step || taken.length < REMEMBERED) {
        keep_places(s, c->next, end, step, many);
    }
    taken.length = end - at;
    add_copy(s, at, taken);
    move_to(c, end, l->line, step);
}

/* Passes some stretches as literals, or as many bytes as there are before a copy of a neighbour that is easy to see. */
static inline __attribute__((always_inline)) void pass_plainly(pag_steps *s, cursor *c, size_t most, size_t step) {
    const pag_lines *l = &s->lines;
    const uint8_t *p = l->bytes;
    const size_t from = c->at;
    const size_t end = (l->size - from < most) ? l->size : from + most;
    size_t at = from;
    if (from < step || from < l->line) {
        return;
    }
    while (at + AT_ONCE <= end && same_bytes(p + at, p + at - step) < AT_ONCE &&
           (l->line > WINDOW || same_bytes(p + at, p + at - l->line) < AT_ONCE)) {
        at += AT_ONCE;
    }
    at = (at + AT_ONCE <= end) ? at : end;
    count_literals(s, p + from, at - from);
    s->literals += at - from;
    move_to(c, at, l->line, step);
}

static inline __attribute__((always_inline)) size_t find(pag_steps *s, size_t start, size_t step, int many) {
    const size_t end = s->lines.size;
    cursor c = {.row_end = s->lines.line};
    move_to(&c, start, s->lines.line, step);
    size_t priced = start;
    while (c.at < end && s->all_literals + 2U * (size_t)s->block.count < BLOCK_SYMBOLS &&
           s->block.count + SPARE_STEPS < s->room) {
        if (s->block.count - s->priced + (c.at - priced) / STRETCH * 16U >= SETTLED) {
            make_prices(s);
            priced = c.at;
        }
        const uint32_t vain = s->vain;
        pass_stretch(s, &c, step, many);
        if (vain != 0U && s->vain != 0U && c.at < end) {
            pass_plainly(s, &c, (size_t)vain * STRETCH, step);
        }
    }
    return c.at;
}

/* Has code of its own for the most frequent pixels. */
static inline __attribute__((always_inline)) size_t find_so_many(pag_steps *s, size_t start, int many) {
    switch (s->lines.step) {
    case 1:
        return find(s, start, 1, many);
    case 3:
        return find(s, start, 3, many);
    case 4:
        return find(s, start, 4, many);
    default:
        return find(s, start, s->lines.step, many);
    }
}

static inline __attribute__((always_inline)) size_t find_any(pag_steps *s, size_t start) {
    return s->is_filtered ? find_so_many(s, start, FEW_CANDIDATES) : find_so_many(s, start, CANDIDATES);
}

#if PAG_X86
static PAG_AVX2 size_t find_avx2(pag_steps *s, size_t start) {
    return find_any(s, start);
}

/* Processors without AVX2 are rare by now, so this one is small rather than fast. */
static size_t find_on_x86(pag_steps *s, size_t start) {
    return pag_cpu_has_avx2() ? find_avx2(s, start)
                              : find(s, start, s->lines.step, s->is_filtered ? FEW_CANDIDATES : CANDIDATES);
}
#endif

size_t pag_steps_find(pag_steps *s, size_t start) {
    if (s->block.count > 0U) {
        pass_on(s->known_literal, s->block.literal_freq, PAG_LITERAL_SYMBOLS, KNOWN);
        pass_on(s->known_distance, s->block.distance_freq, PAG_DISTANCE_SYMBOLS, KNOWN / 2);
    }
    clear_block(s);
    make_prices(s);
#if PAG_X86
    const size_t at = find_on_x86(s, start);
#else
    const size_t at = find_any(s, start);
#endif
    s->list[s->block.count++] = (pag_step){.literals = (uint32_t)s->literals};
    for (uint32_t i = 0; i < 256U; ++i) {
        s->block.literal_freq[i] = literal_count(s, i);
    }
    s->block.literal_freq[PAG_END_SYMBOL] = 1;
    return at;
}
