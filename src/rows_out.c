#include "rows_out.h"

#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "unfilter.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    MOST_COLOURS = 256,
    SMALL_STEP = 12, /* up to this, a sample differs little from the one before */
    SAMPLED = 32, /* of so many bytes, eight are looked at to choose a filter */
};

static inline bool has_blue_first(pagella_layout layout) {
    return layout == PAGELLA_BGRA || layout == PAGELLA_BGRX || layout == PAGELLA_BGR;
}

static inline uint32_t bytes_of(pagella_layout layout) {
    return (layout == PAGELLA_RGB || layout == PAGELLA_BGR) ? 3U : 4U;
}

static uint32_t find_place(const pag_plan *l, uint32_t colour) {
    uint32_t h = colour * 0x9E3779B1U >> (32 - PAG_PLACE_BITS);
    while (l->place[h] != 0U && l->key[h] != colour) {
        h = (h + 1U) & ((1U << PAG_PLACE_BITS) - 1U);
    }
    return h;
}

/* A pixel as it stands in memory, but for a byte that means nothing. */
static inline uint32_t load_pixel(const uint8_t *p, uint32_t bytes, uint32_t always) {
    uint32_t v = 0;
    memcpy(&v, p, bytes);
    return v | always;
}

/* How many pixels from p on equal the one before p, as far as that is quick to tell. */
static inline uint32_t equal_pixels(const uint8_t *p, uint32_t most, uint32_t bytes) {
    uint32_t n = 0;
#if PAG_X86
    const uint32_t each = 16U / bytes;
    for (; n + 16U <= most; n += each) {
        const __m128i a = _mm_loadu_si128((const __m128i *)(const void *)(p + (size_t)n * bytes));
        const __m128i b = _mm_loadu_si128((const __m128i *)(const void *)(p + ((size_t)n * bytes) - bytes));
        const uint32_t differs = ~(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(a, b)) & 0xFFFFU;
        if (differs != 0U) {
            return n + (uint32_t)__builtin_ctz(differs) / bytes;
        }
    }
#else
    (void)p, (void)most, (void)bytes;
#endif
    return n;
}

/* Adds the colours of a row, as they stand in memory. False when there are too many. */
static inline __attribute__((always_inline)) bool list_row(pag_plan *l, const uint8_t *row, uint32_t always,
                                                           uint32_t bytes) {
    const uint32_t width = l->width;
    uint32_t last = ~load_pixel(row, bytes, always);
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t v = load_pixel(row + (size_t)x * bytes, bytes, always);
        if (v == last) {
            x += equal_pixels(row + ((size_t)x + 1U) * bytes, width - x - 1U, bytes);
            continue;
        }
        last = v;
        const uint32_t h = find_place(l, v);
        if (l->place[h] != 0U) {
            continue;
        }
        if (l->colour_count == MOST_COLOURS) {
            return false;
        }
        l->colours[l->colour_count++] = v;
        l->key[h] = v;
        l->place[h] = 1;
    }
    return true;
}

static inline bool may_have_alpha(const pag_plan *l) {
    return l->layout == PAGELLA_RGBA || l->layout == PAGELLA_BGRA;
}

/* Gives the first row that has too many colours, or their count. */
static uint32_t list_colours(pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows) {
    const uint32_t bytes = bytes_of(l->layout);
    const uint32_t always = may_have_alpha(l) ? 0U : 0xFF000000U;
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t *row = pixels + y * stride;
        /* Whole rows often repeat. */
        if (y > 0U && memcmp(row, row - stride, (size_t)l->width * bytes) == 0) {
            continue;
        }
        if (!((bytes == 3U) ? list_row(l, row, always, 3) : list_row(l, row, always, 4))) {
            return y;
        }
    }
    return rows;
}

static uint32_t swap_ends(uint32_t v) {
    return (v & 0xFF00FF00U) | (v >> 16U & 255U) | (v & 255U) << 16U;
}

/* Those with alpha first, so that the others need not say that they have none. */
static int by_alpha(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a;
    const uint32_t y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static bool is_grey(const pag_plan *l) {
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        const uint32_t c = l->colours[i];
        if (c >> 24U != 255U || (c & 255U) != (c >> 8U & 255U) || (c & 255U) != (c >> 16U & 255U)) {
            return false;
        }
    }
    return true;
}

static void use_colours(pag_plan *l) {
    const bool is_swapped = has_blue_first(l->layout);
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        l->colours[i] = is_swapped ? swap_ends(l->colours[i]) : l->colours[i];
    }
    qsort(l->colours, l->colour_count, sizeof *l->colours, by_alpha);
    const uint32_t count = l->colour_count;
    l->bits = (count <= 2U) ? 1U : (count <= 4U) ? 2U : (count <= 16U) ? 4U : 8U;
    l->kind = (l->bits == 8U && is_grey(l)) ? PAG_GREY : PAG_INDEXED;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t c = l->colours[i];
        const uint32_t h = find_place(l, is_swapped ? swap_ends(c) : c);
        l->place[h] = (uint16_t)(1U + ((l->kind == PAG_GREY) ? c & 255U : i));
    }
}

void pag_plan_avoid_grey(pag_plan *l) {
    if (l->kind == PAG_GREY) {
        l->kind = PAG_INDEXED;
        for (uint32_t i = 0; i < l->colour_count; ++i) { /* grey is the same in all layouts */
            l->place[find_place(l, l->colours[i])] = (uint16_t)(1U + i);
        }
    }
}

static bool has_solid_alpha(const pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows) {
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t *row = pixels + y * stride;
        uint8_t all = 255;
        for (uint32_t x = 0; x < l->width; ++x) {
            all &= row[(size_t)x * 4U + 3U];
        }
        if (all != 255U) {
            return false;
        }
    }
    return true;
}

void pag_plan_begin(pag_plan *l, pagella_layout layout, uint32_t width) {
    *l = (pag_plan){.layout = layout, .width = width, .has_few_colours = true, .is_opaque = true};
}

void pag_plan_look(pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows) {
    uint32_t done = 0;
    if (l->has_few_colours) {
        done = list_colours(l, pixels, stride, rows);
        l->has_few_colours = done == rows;
        for (uint32_t i = 0; !l->has_few_colours && i < l->colour_count; ++i) {
            l->is_opaque = l->is_opaque && l->colours[i] >> 24U == 255U;
        }
    }
    if (!l->has_few_colours && l->is_opaque && may_have_alpha(l)) {
        l->is_opaque = has_solid_alpha(l, pixels + done * stride, stride, rows - done);
    }
}

void pag_plan_end(pag_plan *l) {
    if (l->has_few_colours) {
        use_colours(l);
        l->row_bytes = (size_t)(((uint64_t)l->width * l->bits + 7U) / 8U);
        l->step = 1;
        return;
    }
    l->kind = l->is_opaque ? PAG_RGB : PAG_RGBA;
    l->bits = 8;
    l->step = pag_samples(l->kind);
    l->row_bytes = (size_t)l->width * l->step;
}

static inline __attribute__((always_inline)) void index_with(const pag_plan *l, const uint8_t *from, uint8_t *to,
                                                             uint32_t bytes) {
    const uint32_t width = l->width;
    const uint32_t always = may_have_alpha(l) ? 0U : 0xFF000000U;
    uint32_t last = ~load_pixel(from, bytes, always);
    uint32_t index = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t v = load_pixel(from + (size_t)x * bytes, bytes, always);
        if (v == last) {
            const uint32_t more = equal_pixels(from + ((size_t)x + 1U) * bytes, width - x - 1U, bytes);
            memset(to + x, (int)index, (size_t)more + 1U);
            x += more;
            continue;
        }
        last = v;
        index = l->place[find_place(l, v)] - 1U;
        to[x] = (uint8_t)index;
    }
}

/* Puts samples of few bits together, the first one at the top of a byte. */
static void pack_bits(uint8_t *row, uint32_t width, uint32_t bits) {
    const uint32_t each = 8U / bits;
    for (uint32_t x = 0; x < width; x += each) {
        uint32_t byte = 0;
        for (uint32_t k = 0; k < each; ++k) {
            byte = byte << bits | ((x + k < width) ? row[x + k] : 0U);
        }
        row[x / each] = (uint8_t)byte;
    }
}

/* room is for a row of indices, which may be longer than that of the file. */
static void index_row(const pag_plan *l, const uint8_t *from, uint8_t *to, uint8_t *room) {
    const uint32_t width = l->width;
    const uint32_t bytes = bytes_of(l->layout);
    if (l->kind == PAG_GREY) {
        if (bytes == 3U) {
            for (uint32_t x = 0; x < width; ++x) {
                to[x] = from[(size_t)x * 3U];
            }
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                to[x] = from[(size_t)x * 4U];
            }
        }
        return;
    }
    uint8_t *indices = (l->bits == 8U) ? to : room;
    if (bytes == 3U) {
        index_with(l, from, indices, 3);
    } else {
        index_with(l, from, indices, 4);
    }
    if (l->bits != 8U) {
        pack_bits(room, width, l->bits);
        memcpy(to, room, l->row_bytes);
    }
}

#if PAG_X86
/* Drops the fourth bytes and swaps red and blue as asked; gives how many pixels are done. */
static PAG_AVX2 uint32_t pack_quickly(const uint8_t *from, uint8_t *to, uint32_t width, uint32_t bytes, bool swaps) {
    const int8_t b = (int8_t)bytes;
    const int8_t first = swaps ? 2 : 0;
    const int8_t third = swaps ? 0 : 2;
    const __m128i order =
        _mm_setr_epi8(first, 1, third, (int8_t)(b + first), (int8_t)(b + 1), (int8_t)(b + third),
                      (int8_t)(2 * b + first), (int8_t)(2 * b + 1), (int8_t)(2 * b + third), (int8_t)(3 * b + first),
                      (int8_t)(3 * b + 1), (int8_t)(3 * b + third), -1, -1, -1, -1);
    uint32_t x = 0;
    for (; x + 6U <= width; x += 4U) {
        const __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(from + (size_t)x * bytes));
        _mm_storeu_si128((__m128i *)(void *)(to + (size_t)x * 3U), _mm_shuffle_epi8(v, order));
    }
    return x;
}
#endif

/* Red first, and as many bytes as the file has. */
static void pack_row(const pag_plan *l, const uint8_t *from, uint8_t *to) {
    const uint32_t width = l->width;
    const uint32_t bytes = bytes_of(l->layout);
    const bool swaps = has_blue_first(l->layout);
    if (bytes == l->step && !swaps) {
        memcpy(to, from, l->row_bytes);
        return;
    }
    uint32_t x = 0;
#if PAG_X86
    if (l->step == 3U && pag_cpu_has_avx2()) {
        x = pack_quickly(from, to, width, bytes, swaps);
    }
#endif
    for (; x < width; ++x) {
        const uint8_t *p = from + (size_t)x * bytes;
        uint8_t *q = to + (size_t)x * l->step;
        q[0] = p[swaps ? 2 : 0];
        q[1] = p[1];
        q[2] = p[swaps ? 0 : 2];
        if (l->step == 4U) {
            q[3] = p[3];
        }
    }
}

/* These never leave this file, so how other compilers would pass them does not matter. */
#pragma GCC diagnostic ignored "-Wpsabi"

/* Sixteen bytes, and what they are with 16 bits. */
typedef uint8_t bytes16 __attribute__((vector_size(16)));
typedef int16_t wide16 __attribute__((vector_size(32)));

static inline __attribute__((always_inline)) wide16 load_wide(const uint8_t *p) {
    bytes16 v;
    memcpy(&v, p, sizeof v);
    return __builtin_convertvector(v, wide16);
}

/* What a filter looks at for sixteen bytes. */
typedef struct near {
    wide16 left, up, corner;
} near;

static inline __attribute__((always_inline)) near load_near(const uint8_t *row, const uint8_t *above, size_t i,
                                                            size_t step) {
    return (near){load_wide(row + i - step), load_wide(above + i), load_wide(above + i - step)};
}

static inline __attribute__((always_inline)) wide16 size_of(const wide16 *v) {
    const wide16 sign = *v >> 15;
    return (*v ^ sign) - sign;
}

static inline __attribute__((always_inline)) wide16 guess(pag_filter filter, const near *n) {
    const wide16 left = n->left;
    const wide16 up = n->up;
    const wide16 corner = n->corner;
    switch (filter) {
    case PAG_SUB:
        return left;
    case PAG_UP:
        return up;
    case PAG_AVERAGE:
        return (left + up) >> 1;
    case PAG_PAETH: {
        const wide16 by_left = up - corner;
        const wide16 by_up = left - corner;
        const wide16 by_corner = by_left + by_up;
        const wide16 to_left = size_of(&by_left);
        const wide16 to_up = size_of(&by_up);
        const wide16 to_corner = size_of(&by_corner);
        const wide16 is_left = (to_left <= to_up) & (to_left <= to_corner);
        const wide16 is_up = to_up <= to_corner;
        return (left & is_left) | (~is_left & ((up & is_up) | (corner & ~is_up)));
    }
    case PAG_NONE:
    case PAG_FILTERS:
        break;
    }
    return (wide16){0};
}

/*
 * Screens repeat exact pixels, which copies find best in rows without a filter. In photographs and slopes most bytes
 * that differ from both neighbours differ by little, and there a filter leaves small numbers.
 */
static inline __attribute__((always_inline)) bool is_soft(const uint8_t *restrict row, const uint8_t *restrict above,
                                                          size_t size, size_t step) {
    size_t changed = 0;
    size_t small = 0;
    for (size_t i = step; i < size;) {
        const size_t end = (size - i < 240U) ? size : i + 240U;
        uint8_t part_changed = 0;
        uint8_t part_small = 0;
        for (; i < end; ++i) {
            const uint8_t left = row[i - step];
            const uint8_t differs = (row[i] != left) & (row[i] != above[i]);
            const uint8_t far = (uint8_t)(row[i] - left + SMALL_STEP);
            part_changed = (uint8_t)(part_changed + differs);
            part_small = (uint8_t)(part_small + (differs & (far <= 2 * SMALL_STEP)));
        }
        changed += part_changed;
        small += part_small;
    }
    return small * 2U > changed && small * 64U > size;
}

/* The filter that leaves the smallest numbers in a part of the row. */
static inline __attribute__((always_inline)) pag_filter pick(const uint8_t *row, const uint8_t *above, size_t size,
                                                             size_t step) {
    uint32_t cost[PAG_FILTERS] = {0};
    for (size_t i = step; i + 16U <= size;) {
        wide16 sum[PAG_FILTERS] = {{0}};
        for (int n = 0; n < 128 && i + 16U <= size; ++n, i += 2U * SAMPLED) {
            const wide16 here = load_wide(row + i);
            const near around = load_near(row, above, i, step);
            for (int f = PAG_SUB; f < PAG_FILTERS; ++f) {
                const wide16 rest = (here - guess((pag_filter)f, &around)) << 8 >> 8;
                sum[f] += size_of(&rest);
            }
        }
        for (int f = PAG_SUB; f < PAG_FILTERS; ++f) {
            for (int k = 0; k < 16; ++k) {
                const int value = sum[f][k];
                cost[f] += (uint32_t)value;
            }
        }
    }
    pag_filter best = PAG_PAETH;
    for (int f = PAG_SUB; f < PAG_PAETH; ++f) {
        best = (cost[f] < cost[best]) ? (pag_filter)f : best;
    }
    return best;
}

/* Bytes behind the row that are read and written mean nothing. */
static inline __attribute__((always_inline)) void
filter_with(pag_filter filter, const uint8_t *row, const uint8_t *above, uint8_t *out, size_t size, size_t step) {
    for (size_t i = step; i < size; i += 16U) {
        const near around = load_near(row, above, i, step);
        const wide16 v = load_wide(row + i) - guess(filter, &around);
        const bytes16 coded = __builtin_convertvector(v, bytes16);
        const size_t n = size - i;
        memcpy(out + i, &coded, (n < 16U) ? n : 16U);
    }
}

static inline __attribute__((always_inline)) void
filter_row(pag_filter filter, const uint8_t *row, const uint8_t *above, uint8_t *out, size_t size, size_t step) {
    for (size_t i = 0; i < step; ++i) { /* nothing is to the left */
        const uint32_t up = (filter == PAG_SUB) ? 0U : (filter == PAG_AVERAGE) ? above[i] / 2U : above[i];
        out[i] = (uint8_t)(row[i] - up);
    }
    switch (filter) {
    case PAG_SUB:
        filter_with(PAG_SUB, row, above, out, size, step);
        break;
    case PAG_UP:
        filter_with(PAG_UP, row, above, out, size, step);
        break;
    case PAG_AVERAGE:
        filter_with(PAG_AVERAGE, row, above, out, size, step);
        break;
    case PAG_PAETH:
        filter_with(PAG_PAETH, row, above, out, size, step);
        break;
    case PAG_NONE:
    case PAG_FILTERS:
        break;
    }
}

static inline __attribute__((always_inline)) void filter_rows(const pag_plan *l, uint32_t count, uint8_t *lines,
                                                              uint8_t *room) {
    const size_t size = l->row_bytes;
    const size_t line = size + 1U;
    const size_t step = l->step;
    pag_filter last = PAG_NONE;
    for (uint32_t y = 0; y < count; ++y) {
        uint8_t *row = lines + y * line + 1U;
        pag_filter filter = PAG_NONE;
        if (y == 0U) { /* no filter that looks up */
            memset(room, 0, size);
            filter = is_soft(row, room, size, step) ? PAG_SUB : PAG_NONE;
        } else if (is_soft(row, row - line, size, step)) {
            filter = pick(row, row - line, size, step);
        } else if (last != PAG_NONE && memcmp(row, row - line, size) == 0) {
            /* It repeats the one above only while that has no filter. Otherwise it becomes zeros. */
            filter = PAG_UP;
        }
        row[-1] = (uint8_t)filter;
        last = filter;
    }
    for (uint32_t y = count; y-- > 0U;) { /* from the bottom up, so that the row above still has its pixels */
        uint8_t *row = lines + y * line + 1U;
        if (row[-1] != PAG_NONE) {
            const uint8_t behind = row[size]; /* the next row's filter */
            memcpy(room, row, size);
            filter_row((pag_filter)row[-1], room, (y == 0U) ? room : row - line, row, size, step);
            row[size] = behind;
        }
    }
}

#if PAG_X86
static PAG_AVX2 void filter_rows_avx2(const pag_plan *l, uint32_t count, uint8_t *lines, uint8_t *room) {
    filter_rows(l, count, lines, room);
}
#endif

void pag_rows_filter(const pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t count, uint8_t *lines,
                     uint8_t *room) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *from = pixels + i * stride;
        uint8_t *to = lines + i * (l->row_bytes + 1U);
        to[0] = PAG_NONE;
        if (l->has_few_colours) {
            index_row(l, from, to + 1, room);
        } else {
            pack_row(l, from, to + 1);
        }
    }
    if (l->has_few_colours) {
        return;
    }
#if PAG_X86
    if (pag_cpu_has_avx2()) {
        filter_rows_avx2(l, count, lines, room);
        return;
    }
#endif
    filter_rows(l, count, lines, room);
}
