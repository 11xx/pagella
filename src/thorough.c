#include "thorough.h"

#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "little.h"

enum {
    WINDOW = 1 << 15,
    KEY_BITS = 15,
    SEGMENT = 1 << 17, /* bytes whose ways are found together */
    ROOM = 8 * SEGMENT, /* copies of a segment */
    MOST_FOUND = 32, /* copies that begin at a byte */
    DEPTH = 16, /* places that are looked at for each */
    LONG = 192, /* copies from here on are taken without looking at others */
    REMEMBERED = 32, /* bytes at the end of those that others may copy from */
    PASSES = 2,
    UNIT = 1500, /* symbols that always stay together in a block */
    UNITS = SEGMENT / UNIT + 1,
    BIT = 256, /* prices are parts of a bit */
    LEAST_PRICE = BIT,
    MOST_PRICE = 14 * BIT,
    /* About what the head of a block takes, and the length of each code in it. */
    HEAD_PRICE = 50 * BIT,
    CODE_PRICE = 4 * BIT,
    NOWHERE = 0x7FFFFFFF,
    LANES = 8,
};

/* The longest copy that is so near. */
typedef struct found {
    uint16_t length;
    uint16_t distance; /* less 1 */
} found;

typedef struct counts {
    uint32_t literal[PAG_LITERAL_SYMBOLS], distance[PAG_DISTANCE_SYMBOLS];
} counts;

typedef struct prices {
    uint32_t literal[256];
    uint32_t length[PAG_MOST_MATCH + 1 + LANES];
    uint32_t distance[PAG_DISTANCE_SYMBOLS]; /* with the bits behind the symbol */
} prices;

/* Units that share codes. */
typedef struct part {
    counts n;
    uint64_t bits;
    uint64_t joined; /* what this one and the next would take as one */
    uint32_t end; /* in the segment */
} part;

struct pag_thorough {
    pag_lines lines;
    uint32_t three[1 << KEY_BITS], four[1 << KEY_BITS]; /* the last place of so many bytes, and 1 */
    uint32_t side[WINDOW][2]; /* below each place, those with smaller bytes and with larger ones */
    size_t quiet; /* no copies are looked for up to here */
    size_t segment, segment_end;
    uint32_t parts, next; /* blocks of the segment, and the one that is given next */
    uint32_t next_step;
    pag_block block;
    part part[UNITS];
    prices price[UNITS];
    uint32_t first[SEGMENT + 1]; /* of the copies of each byte */
    uint32_t cost[SEGMENT + PAG_MOST_MATCH + LANES + 1];
    uint32_t way[SEGMENT + PAG_MOST_MATCH + LANES + 1]; /* a length, and above it the distance less 1 */
    pag_step steps[SEGMENT / 3 + UNITS + 1];
    found list[ROOM];
};

pag_thorough *pag_thorough_new(void) {
    return malloc(sizeof(pag_thorough));
}

void pag_thorough_free(pag_thorough *t) {
    free(t);
}

const pag_block *pag_thorough_block(const pag_thorough *t) {
    return &t->block;
}

void pag_thorough_begin(pag_thorough *t, const pag_lines *lines) {
    t->lines = *lines;
    memset(t->three, 0, sizeof t->three);
    memset(t->four, 0, sizeof t->four);
    t->quiet = 0;
    t->segment_end = 0;
    t->parts = 0;
    t->next = 0;
}

/* The binary logarithm in 1024 parts, off by no more than 8 of them, from integers and exact conversions alone. */
static inline uint32_t logarithm(uint32_t v) {
    const float exact = (float)(int32_t)v;
    uint32_t bits;
    memcpy(&bits, &exact, sizeof bits);
    const uint32_t rest = bits >> 13U & 1023U;
    return (bits >> 13U) - (127U << 10U) + (rest * (1024U - rest) * 351U >> 20U);
}

/* What symbols take that come so often, without the bits behind them. */
static inline uint64_t entropy(const uint32_t *freq, uint32_t symbols) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < symbols; ++i) {
        total += freq[i];
    }
    const uint32_t all = logarithm(total | 1U);
    uint64_t bits = 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < symbols; ++i) {
        bits += (uint64_t)freq[i] * (all - logarithm(freq[i] | (freq[i] == 0U ? total | 1U : 0U)));
        used += (freq[i] != 0U) ? 1U : 0U;
    }
    return bits * BIT / 1024U + (uint64_t)used * CODE_PRICE;
}

static uint64_t bits_of(const counts *n) {
    return HEAD_PRICE + entropy(n->literal, PAG_LITERAL_SYMBOLS) + entropy(n->distance, PAG_DISTANCE_SYMBOLS);
}

static void price_all(const uint32_t *freq, uint32_t symbols, uint32_t *price) {
    uint32_t total = 1;
    for (uint32_t i = 0; i < symbols; ++i) {
        total += freq[i];
    }
    for (uint32_t i = 0; i < symbols; ++i) {
        /* What never came is a bit dearer than what came once. */
        const uint32_t come = logarithm(total) + ((freq[i] == 0U) ? 1024U : 0U) - logarithm(freq[i] | (freq[i] == 0U));
        const uint32_t bits = come * BIT / 1024U;
        price[i] = (bits < LEAST_PRICE) ? LEAST_PRICE : (bits > MOST_PRICE) ? MOST_PRICE : bits;
    }
}

static void make_prices(const counts *n, prices *to) {
    uint32_t literal[PAG_LITERAL_SYMBOLS];
    price_all(n->literal, PAG_LITERAL_SYMBOLS, literal);
    memcpy(to->literal, literal, sizeof to->literal);
    for (uint32_t i = 0; i < PAG_MOST_MATCH + 1U + LANES; ++i) {
        to->length[i] = NOWHERE / 2;
    }
    for (uint32_t i = 3; i <= PAG_MOST_MATCH; ++i) {
        const uint32_t symbol = pag_length_symbol(i);
        to->length[i] = literal[PAG_FIRST_LENGTH + symbol] + BIT * pag_length_more[symbol];
    }
    price_all(n->distance, PAG_DISTANCE_SYMBOLS, to->distance);
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        to->distance[i] += BIT * pag_distance_more(i);
    }
}

/* Before the first way there is only a guess: the bytes as they are, less often, and a few copies of all kinds. */
static void guess(pag_thorough *t) {
    counts n = {{0}, {0}};
    for (size_t i = t->segment; i < t->segment_end; ++i) {
        n.literal[t->lines.bytes[i]] += 1U;
    }
    for (uint32_t i = 0; i < 256U; ++i) {
        n.literal[i] = (n.literal[i] + 3U) / 4U;
    }
    for (uint32_t i = PAG_FIRST_LENGTH; i < PAG_LITERAL_SYMBOLS; ++i) {
        n.literal[i] = (uint32_t)(t->segment_end - t->segment) / 400U + 1U;
    }
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        n.distance[i] = 1;
    }
    make_prices(&n, &t->price[0]);
}

static inline uint64_t load(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return pag_little64(v);
}

static inline uint32_t equal_bytes(const uint8_t *a, const uint8_t *b, uint32_t most) {
    uint32_t n = 0;
    while (n < most) {
        const uint64_t differs = load(a + n) ^ load(b + n);
        if (differs != 0U) {
            n += (uint32_t)__builtin_ctzll(differs) >> 3U;
            break;
        }
        n += 8U;
    }
    return (n < most) ? n : most;
}

/*
 * Places with the same four bytes make a tree: those whose bytes are smaller stand on one side of each, those whose
 * bytes are larger on the other. A new place becomes the root, and takes the tree apart on the way down. It meets the
 * places in the order in which they came, latest first, and each longer copy that it finds is therefore the nearest
 * of its length. first and count are where the list of this place begins and ends. Gives its new end.
 */
static uint32_t grow_tree(pag_thorough *t, size_t at, uint32_t place, uint32_t longest, uint32_t first,
                          uint32_t count) {
    const uint8_t *p = t->lines.bytes + at;
    const size_t left = t->lines.size - at;
    const uint32_t most = (left < PAG_MOST_MATCH) ? (uint32_t)left : PAG_MOST_MATCH;
    const uint32_t end = (first + MOST_FOUND < ROOM) ? first + MOST_FOUND : ROOM;
    uint32_t *smaller = &t->side[at & (WINDOW - 1U)][0]; /* where the next smaller place is to be hung */
    uint32_t *larger = &t->side[at & (WINDOW - 1U)][1];
    uint32_t in_smaller = 0; /* bytes that all places have in common that are still to come on that side */
    uint32_t in_larger = 0;
    for (uint32_t depth = 0; place != 0U && at + 1U - place < WINDOW && depth < DEPTH; ++depth) {
        const uint8_t *q = t->lines.bytes + place - 1U;
        uint32_t *side = t->side[(place - 1U) & (WINDOW - 1U)];
        const uint32_t known = (in_smaller < in_larger) ? in_smaller : in_larger;
        const uint32_t n = known + equal_bytes(p + known, q + known, most - known);
        if (n > longest) {
            longest = n;
            count -= (count == end && count > first) ? 1U : 0U; /* the longest one is what counts */
            if (count < end) {
                t->list[count++] = (found){.length = (uint16_t)n, .distance = (uint16_t)(at - place)};
            }
        }
        if (n == most) { /* this place stands for the old one from now on */
            *smaller = side[0];
            *larger = side[1];
            return count;
        }
        if (q[n] < p[n]) {
            *smaller = place;
            smaller = &side[1];
            place = side[1];
            in_smaller = n;
        } else {
            *larger = place;
            larger = &side[0];
            place = side[0];
            in_larger = n;
        }
    }
    *smaller = 0;
    *larger = 0;
    return count;
}

static inline uint32_t key_of(uint32_t v) {
    return v * 0x9E3779B1U >> (32 - KEY_BITS);
}

/* Lists the copies that begin at a byte, each longer than all that are nearer. Gives the end of the list. */
static uint32_t list_copies(pag_thorough *t, size_t at, uint32_t count) {
    const uint32_t v = (uint32_t)load(t->lines.bytes + at);
    uint32_t *three = &t->three[key_of(v << 8U)];
    uint32_t *four = &t->four[key_of(v)];
    const uint32_t first = count;
    uint32_t longest = 2;
    if (count < ROOM && *three != 0U && at + 1U - *three < WINDOW) {
        const uint32_t n = equal_bytes(t->lines.bytes + at, t->lines.bytes + *three - 1U, 4);
        if (n == 3U) { /* the tree has the longer ones */
            t->list[count++] = (found){.length = 3, .distance = (uint16_t)(at - *three)};
            longest = 3;
        }
    }
    count = grow_tree(t, at, *four, longest, first, count);
    *three = (uint32_t)at + 1U;
    *four = (uint32_t)at + 1U;
    /* None goes beyond the end of the segment. */
    const size_t left = t->segment_end - at;
    while (count > first && t->list[count - 1U].length > left) {
        if (left < 3U || (count - first > 1U && t->list[count - 2U].length >= left)) {
            count -= 1U;
        } else {
            t->list[count - 1U].length = (uint16_t)left;
        }
    }
    return count;
}

/* Lists all copies of a segment that are worth a thought. */
static void list_segment(pag_thorough *t) {
    uint32_t count = 0;
    for (size_t at = t->segment; at < t->segment_end; ++at) {
        const uint32_t first = count;
        t->first[at - t->segment] = first;
        if (t->lines.size - at < 4U || (at < t->quiet && t->quiet - at > REMEMBERED)) {
            continue;
        }
        count = list_copies(t, at, count);
        if (at < t->quiet) {
            count = first;
        } else if (count > first && t->list[count - 1U].length >= LONG) {
            t->quiet = at + t->list[count - 1U].length;
        }
    }
    t->first[t->segment_end - t->segment] = count;
}

typedef uint32_t lanes __attribute__((vector_size(4 * LANES)));

/* These never leave this file, so how other compilers would pass them does not matter. */
#pragma GCC diagnostic ignored "-Wpsabi"

/* Reaches the bytes behind i by copies of some lengths, where that is cheaper. */
static inline __attribute__((always_inline)) void reach(pag_thorough *t, const prices *q, size_t i, uint32_t length,
                                                        found f, uint32_t cost) {
    const lanes base = cost - (lanes){0};
    const lanes more = {0, 1, 2, 3, 4, 5, 6, 7};
    for (; length <= f.length; length += LANES) {
        lanes price;
        lanes old;
        lanes way;
        memcpy(&price, q->length + length, sizeof price);
        memcpy(&old, t->cost + i + length, sizeof old);
        memcpy(&way, t->way + i + length, sizeof way);
        const lanes lengths = length + more;
        const lanes new = base + price;
        const lanes is_better = (lanes)((new < old) & (lengths <= f.length));
        const lanes cheapest = (new & is_better) | (old & ~is_better);
        way = ((lengths | (uint32_t)f.distance << 16U) & is_better) | (way & ~is_better);
        memcpy(t->cost + i + length, &cheapest, sizeof cheapest);
        memcpy(t->way + i + length, &way, sizeof way);
    }
}

/* Finds the cheapest way through the segment, with the prices of each of its blocks. */
static inline __attribute__((always_inline)) void find_way(pag_thorough *t) {
    const uint8_t *p = t->lines.bytes + t->segment;
    const uint32_t size = (uint32_t)(t->segment_end - t->segment);
    for (uint32_t i = 1; i < size + PAG_MOST_MATCH + LANES + 1U; ++i) {
        t->cost[i] = NOWHERE;
    }
    t->cost[0] = 0;
    for (uint32_t i = 0, k = 0; i < size; ++i) {
        k += (i >= t->part[k].end) ? 1U : 0U;
        const prices *q = &t->price[k];
        const uint32_t cost = t->cost[i];
        const uint32_t next = cost + q->literal[p[i]];
        if (next < t->cost[i + 1U]) {
            t->cost[i + 1U] = next;
            t->way[i + 1U] = 1;
        }
        const found *f = t->list + t->first[i];
        const found *end = t->list + t->first[i + 1U];
        if (f < end && end[-1].length >= LONG) {
            f = end - 1;
            reach(t, q, i, f->length, *f, cost + q->distance[pag_distance_symbol(f->distance)]);
            continue;
        }
        for (uint32_t length = 3; f < end; length = f->length + 1U, ++f) {
            reach(t, q, i, length, *f, cost + q->distance[pag_distance_symbol(f->distance)]);
        }
    }
}

static void count_step(counts *n, uint32_t way, uint8_t literal) {
    const uint32_t length = way & 0xFFFFU;
    if (length == 1U) {
        n->literal[literal] += 1U;
        return;
    }
    n->literal[PAG_FIRST_LENGTH + pag_length_symbol(length)] += 1U;
    n->distance[pag_distance_symbol(way >> 16U)] += 1U;
}

/* Turns the way around, so that each byte where a step begins has that step, and counts the symbols of each unit. */
static void make_units(pag_thorough *t) {
    const uint8_t *p = t->lines.bytes + t->segment;
    const uint32_t size = (uint32_t)(t->segment_end - t->segment);
    uint32_t step = t->way[size];
    for (uint32_t at = size; at > 0U;) {
        at -= step & 0xFFFFU;
        const uint32_t earlier = t->way[at];
        t->way[at] = step;
        step = earlier;
    }
    t->parts = 0;
    for (uint32_t at = 0; at < size;) {
        part *u = &t->part[t->parts++];
        u->n = (counts){{0}, {0}};
        u->n.literal[PAG_END_SYMBOL] = 1;
        for (uint32_t k = 0; k < UNIT && at < size; ++k) {
            count_step(&u->n, t->way[at], p[at]);
            at += t->way[at] & 0xFFFFU;
        }
        u->end = at;
    }
}

static inline __attribute__((always_inline)) void add_counts(const counts *a, const counts *b, counts *to) {
    for (uint32_t i = 0; i < PAG_LITERAL_SYMBOLS; ++i) {
        to->literal[i] = a->literal[i] + b->literal[i];
    }
    for (uint32_t i = 0; i < PAG_DISTANCE_SYMBOLS; ++i) {
        to->distance[i] = a->distance[i] + b->distance[i];
    }
    to->literal[PAG_END_SYMBOL] = 1;
}

static inline __attribute__((always_inline)) void weigh_joined(pag_thorough *t, uint32_t i) {
    if (i + 1U < t->parts) {
        counts n;
        add_counts(&t->part[i].n, &t->part[i + 1U].n, &n);
        t->part[i].joined = bits_of(&n);
    }
}

/* Joins neighbours as long as that saves something, those first that save the most. */
static inline __attribute__((always_inline)) void join_units(pag_thorough *t) {
    for (uint32_t i = 0; i < t->parts; ++i) {
        t->part[i].bits = bits_of(&t->part[i].n);
        weigh_joined(t, i);
    }
    while (t->parts > 1U) {
        uint32_t best = 0;
        uint64_t most = 0;
        for (uint32_t i = 0; i + 1U < t->parts; ++i) {
            const uint64_t apart = t->part[i].bits + t->part[i + 1U].bits;
            const uint64_t saved = (apart > t->part[i].joined) ? apart - t->part[i].joined : 0U;
            best = (saved > most) ? i : best;
            most = (saved > most) ? saved : most;
        }
        if (most == 0U) {
            break;
        }
        part *a = &t->part[best];
        a->bits = a->joined;
        a->end = a[1].end;
        add_counts(&a->n, &a[1].n, &a->n);
        memmove(a + 1, a + 2, (t->parts - best - 2U) * sizeof *a);
        t->parts -= 1U;
        weigh_joined(t, best);
        if (best > 0U) {
            weigh_joined(t, best - 1U);
        }
    }
    for (uint32_t i = 0; i < t->parts; ++i) {
        make_prices(&t->part[i].n, &t->price[i]);
    }
}

static inline __attribute__((always_inline)) void pass(pag_thorough *t) {
    find_way(t);
    make_units(t);
    join_units(t);
}

#if PAG_X86
static PAG_AVX2 void pass_avx2(pag_thorough *t) {
    pass(t);
}
#endif

/* Finds the blocks of the next segment. The last prices are the first guess for it. */
static void find_segment(pag_thorough *t) {
    const bool is_first = t->segment_end == 0U;
    const size_t left = t->lines.size - t->segment_end;
    t->segment = t->segment_end;
    t->segment_end += (left < SEGMENT) ? left : SEGMENT;
    if (is_first) {
        guess(t);
    } else {
        t->price[0] = t->price[t->parts - 1U];
    }
    t->part[0].end = (uint32_t)(t->segment_end - t->segment);
    list_segment(t);
    for (uint32_t k = 0; k < PASSES; ++k) {
#if PAG_X86
        if (pag_cpu_has_avx2()) {
            pass_avx2(t);
            continue;
        }
#endif
        pass(t);
    }
    t->next = 0;
    t->next_step = 0;
}

size_t pag_thorough_find(pag_thorough *t, size_t start) {
    if (t->next == t->parts) {
        find_segment(t);
    }
    const part *b = &t->part[t->next++];
    pag_step *steps = t->steps + t->next_step;
    uint32_t count = 0;
    uint32_t literals = 0;
    for (uint32_t at = (uint32_t)(start - t->segment); at < b->end;) {
        const uint32_t length = t->way[at] & 0xFFFFU;
        if (length == 1U) {
            literals += 1U;
        } else {
            steps[count++] = (pag_step){literals, (uint16_t)length, (uint16_t)(t->way[at] >> 16U)};
            literals = 0;
        }
        at += length;
    }
    steps[count++] = (pag_step){.literals = literals};
    t->next_step += count;
    t->block.steps = steps;
    t->block.count = count;
    memcpy(t->block.literal_freq, b->n.literal, sizeof b->n.literal);
    memcpy(t->block.distance_freq, b->n.distance, sizeof b->n.distance);
    return t->segment + b->end;
}
