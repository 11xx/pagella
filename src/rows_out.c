#include "rows_out.h"

#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "little.h"
#include "prefix_code.h"
#include "unfilter.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    MOST_COLOURS = 256,
    SMALL_STEP = 12, /* up to this, a sample differs little from the one before */
    SMALL_DEEP_STEP = 12 * 257, /* and one of 16 bits */
    LARGE = 32, /* numbers from here on take equally many bits, as far as filters are concerned */
    /* Pieces with fewer or more small changes than these, of 16, need no estimate. */
    LEAST_SOFT = 6,
    SURELY_SOFT = 15,
    LOOKED_BYTES = 48 * 1024, /* of a long piece */
    PART_ROWS = 8,
    COUNTED_ROWS = 4, /* one of so many tells how soft a long piece is */
    SEEN_BITS = 12,
    RUN_PRICE = 4 * 16, /* sixteenths of a bit */
    SEEN_PRICE = 6 * 16,
    SEEN_BYTE_PRICE = 24, /* where a pixel has no more than two */
    FEW_BYTES = 4, /* those of a pair are at least so many */
    SAMPLED = 32, /* of so many bytes, eight are looked at to choose a filter */
};

/* What stands in a spare place: full, so that the file need not say that any colour has alpha. */
#define NO_COLOUR UINT32_C(0xFF000000)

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

/* A pixel with its first byte lowest, but for a byte that means nothing. */
static inline uint32_t load_pixel(const uint8_t *p, uint32_t bytes, uint32_t always) {
    uint32_t v = 0;
    memcpy(&v, p, bytes);
    return pag_little32(v) | always;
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
        if (l->colour_count < MOST_COLOURS) {
            l->colours[l->colour_count++] = v;
        } else if (l->spare != 0U) {
            l->colours[l->spare] = v;
            l->spare = 0;
        } else {
            return false;
        }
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

/* Whether all colours are among those that grey with so few bits has. */
static bool is_even_grey(const pag_plan *l) {
    const uint32_t gap = 255U / ((1U << l->bits) - 1U);
    bool is_even = is_grey(l);
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        is_even = is_even && (l->colours[i] & 255U) % gap == 0U;
    }
    return is_even;
}

static void use_colours(pag_plan *l) {
    const bool is_swapped = has_blue_first(l->layout);
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        l->colours[i] = is_swapped ? swap_ends(l->colours[i]) : l->colours[i];
    }
    qsort(l->colours, l->colour_count, sizeof *l->colours, by_alpha);
    const uint32_t count = l->colour_count;
    l->bits = (count <= 2U) ? 1U : (count <= 4U) ? 2U : (count <= 16U) ? 4U : 8U;
    l->kind = is_even_grey(l) ? PAG_GREY : PAG_INDEXED;
    const uint32_t gap = 255U / ((1U << l->bits) - 1U);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t c = l->colours[i];
        const uint32_t h = find_place(l, is_swapped ? swap_ends(c) : c);
        l->place[h] = (uint16_t)(1U + ((l->kind == PAG_GREY) ? (c & 255U) / gap : i));
    }
}

/* Makes a grey picture an indexed one, whose colours are red, green and blue. */
static void avoid_grey(pag_plan *l) {
    l->kind = PAG_INDEXED;
    for (uint32_t i = 0; i < l->colour_count; ++i) { /* grey is the same in all layouts */
        l->place[find_place(l, l->colours[i])] = (uint16_t)(1U + i);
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

static bool is_grey_with_alpha(const uint8_t *pixels, size_t stride, uint32_t width, uint32_t rows) {
    uint32_t differs = 0;
    for (uint32_t y = 0; y < rows && differs == 0U; ++y) {
        const uint8_t *row = pixels + y * stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t v = load_pixel(row + (size_t)x * 4U, 4, 0);
            differs |= (v ^ v >> 8U) & 0xFFFFU;
        }
    }
    return differs == 0U;
}

/* The first pixel that is not full. There has to be one. */
static uint32_t find_clear(const uint8_t *pixels, size_t stride, uint32_t width) {
    for (uint32_t x = 0;; x = (x + 1U == width) ? 0U : x + 1U, pixels += (x == 0U) ? stride : 0U) {
        const uint32_t v = load_pixel(pixels + (size_t)x * 4U, 4, 0);
        if (v >> 24U != 255U) {
            return v;
        }
    }
}

/* Whether one colour is clear in all of its pixels, and all others are full. */
static bool has_one_clear(const uint8_t *pixels, size_t stride, uint32_t width, uint32_t rows, uint32_t clear) {
    const uint32_t full = clear | 0xFF000000U;
    uint32_t bad = clear >> 24U;
    for (uint32_t y = 0; y < rows && bad == 0U; ++y) {
        const uint8_t *row = pixels + y * stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t v = load_pixel(row + (size_t)x * 4U, 4, 0);
            bad |= (uint32_t)(v != clear) & ((uint32_t)(v < 0xFF000000U) | (uint32_t)(v == full));
        }
    }
    return bad == 0U;
}

/* How a picture with alpha and many colours does with fewer samples, if it is looked at as a whole. */
static void look_for_less(pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows) {
    l->is_grey = is_grey_with_alpha(pixels, stride, l->width, rows);
    const uint32_t clear = find_clear(pixels, stride, l->width);
    l->has_key = !l->is_grey && has_one_clear(pixels, stride, l->width, rows, clear);
    l->key_colour = has_blue_first(l->layout) ? swap_ends(clear) : clear;
}

void pag_plan_begin(pag_plan *l, pagella_layout layout, uint32_t width) {
    *l = (pag_plan){
        .layout = pag_is_deep(layout) ? PAGELLA_RGBA : layout,
        .is_deep = pag_is_deep(layout),
        .shape = pag_shape_of(layout),
        .facts = {.is_narrow = true, .is_opaque = true, .is_grey = true},
        .width = width,
        .has_few_colours = true,
        .is_opaque = true,
    };
}

void pag_plan_assume(pag_plan *l, pagella_layout layout, uint32_t width) {
    pag_plan_begin(l, layout, width);
    l->has_few_colours = false;
    l->is_opaque = !may_have_alpha(l);
    l->facts = (pag_facts){
        .is_narrow = l->shape.bits == 8U,
        .is_opaque = !pag_shape_has_alpha(&l->shape),
        .is_grey = pag_shape_is_grey(&l->shape),
    };
}

static void look_deep(pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows, uint8_t *room) {
    pag_deep_look(&l->shape, pixels, stride, l->width, rows, &l->facts);
    l->has_few_colours = l->has_few_colours && l->facts.is_narrow;
    const size_t size = (size_t)l->width * pag_shape_bytes(&l->shape);
    for (uint32_t y = 0; l->has_few_colours && y < rows; ++y) {
        const uint8_t *row = pixels + y * stride;
        if (y == 0U || memcmp(row, row - stride, size) != 0) {
            pag_deep_narrow(&l->shape, row, l->width, room);
            l->has_few_colours = list_colours(l, room, 0, 1) == 1U;
        }
    }
}

void pag_plan_look(pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t rows, uint8_t *room) {
    if (l->is_deep) {
        look_deep(l, pixels, stride, rows, room);
        return;
    }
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
    if (l->is_looked_at || l->has_few_colours || l->is_opaque) {
        l->is_grey = false;
        l->has_key = false;
    } else {
        look_for_less(l, pixels, stride, rows);
    }
    l->is_looked_at = true;
}

/* The kind of a picture that has no list of colours. */
static void choose_samples(pag_plan *l, pag_profile profile) {
    const bool is_opaque = l->is_deep ? l->facts.is_opaque : l->is_opaque;
    const bool is_grey_picture = l->is_deep ? l->facts.is_grey : l->is_grey;
    l->kind = (is_opaque || l->has_key) ? PAG_RGB : PAG_RGBA;
    if (is_grey_picture && profile != PAG_RGB_PROFILE) {
        l->kind = is_opaque ? PAG_GREY : PAG_GREY_ALPHA;
    }
    l->bits = (l->is_deep && !l->facts.is_narrow) ? 16U : 8U;
    l->step = pag_samples(l->kind) * l->bits / 8U;
    l->row_bytes = (size_t)l->width * l->step;
}

void pag_plan_end(pag_plan *l, pag_profile profile) {
    l->has_few_colours = l->has_few_colours && profile != PAG_GREY_PROFILE;
    if (!l->has_few_colours) {
        choose_samples(l, profile);
        return;
    }
    use_colours(l);
    if (l->kind == PAG_GREY && profile == PAG_RGB_PROFILE) {
        avoid_grey(l);
    }
    l->row_bytes = (size_t)(((uint64_t)l->width * l->bits + 7U) / 8U);
    l->step = 1;
}

size_t pag_plan_list_bytes(const pag_plan *l) {
    size_t clear = 0;
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        clear += (l->colours[i] >> 24U != 255U) ? 1U : 0U;
    }
    const size_t around = PAG_CHUNK_HEAD + PAG_CHUNK_END;
    clear += (clear != 0U) ? around : 0U;
    return (l->kind == PAG_INDEXED) ? around + 3U * (size_t)l->colour_count + clear : 0U;
}

/* The list now has red first, and the colours with alpha stand in front. */
void pag_plan_drop_list(pag_plan *l, pag_profile profile) {
    uint8_t listed[4 * MOST_COLOURS];
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        const uint32_t bytes = pag_little32(l->colours[i]);
        memcpy(listed + (size_t)i * 4U, &bytes, 4);
    }
    l->is_opaque = l->colours[0] >> 24U == 255U;
    l->is_grey = is_grey_with_alpha(listed, 0, l->colour_count, 1);
    l->has_key = !l->is_opaque && !l->is_grey && has_one_clear(listed, 0, l->colour_count, 1, l->colours[0]);
    l->key_colour = l->colours[0];
    l->has_few_colours = false;
    choose_samples(l, profile);
}

void pag_plan_keep_spare(pag_plan *l, uint32_t colour) {
    if (l->spare == 0U && l->colour_count < MOST_COLOURS && l->place[find_place(l, colour)] == 0U) {
        l->spare = l->colour_count++;
        l->colours[l->spare] = NO_COLOUR;
    }
}

bool pag_plan_take_spare(pag_plan *l, uint32_t colour) {
    const uint32_t h = find_place(l, colour);
    if (l->place[h] == 0U && l->spare != 0U) {
        l->colours[l->spare] = colour;
        l->spare = 0;
        l->key[h] = colour;
        l->place[h] = 1;
    }
    return l->place[h] != 0U;
}

void pag_plan_free_spare(pag_plan *l, uint32_t place) {
    l->place[find_place(l, l->colours[place])] = 0; /* it came last, so no search for another one passes here */
    l->colours[place] = NO_COLOUR;
    l->spare = place;
}

void pag_plan_drop_spare(pag_plan *l) {
    if (l->spare != 0U && l->spare + 1U == l->colour_count) {
        l->colour_count = l->spare;
        l->spare = 0;
    }
}

void pag_plan_use(pag_plan *l, uint32_t width, pag_kind kind) {
    l->width = width;
    l->kind = kind;
    l->bits = 8;
    l->step = pag_samples(kind);
    l->row_bytes = (size_t)width * l->step;
    l->has_few_colours = kind == PAG_INDEXED;
    l->has_key = false;
    for (uint32_t i = 0; l->has_few_colours && i < l->colour_count; ++i) {
        if (i == 0U || i != l->spare) { /* the spare place is never the first */
            l->place[find_place(l, l->colours[i])] = (uint16_t)(1U + i);
        }
    }
}

static inline __attribute__((always_inline)) bool index_with(const pag_plan *l, const uint8_t *from, uint8_t *to,
                                                             uint32_t bytes) {
    const uint32_t width = l->width;
    const uint32_t always = may_have_alpha(l) ? 0U : 0xFF000000U;
    uint32_t last = ~load_pixel(from, bytes, always);
    uint32_t index = 0;
    uint32_t all = 0; /* an index that is not there has all bits */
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
        all |= index;
        to[x] = (uint8_t)index;
    }
    return all <= 255U;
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

/* Whether a row is grey, and full where it may have alpha. */
static bool is_grey_row(const uint8_t *row, uint32_t width, uint32_t bytes, bool has_alpha) {
    uint32_t differs = 0;
    for (size_t x = 0; x < width; ++x) {
        const uint8_t *p = row + x * bytes;
        differs |= (uint32_t)((p[0] ^ p[1]) | (p[0] ^ p[2])) | (has_alpha ? p[3] ^ 255U : 0U);
    }
    return differs == 0U;
}

/* room is for a row of indices, which may be longer than that of the file. */
static bool index_row(const pag_plan *l, const uint8_t *from, uint8_t *to, uint8_t *room) {
    const uint32_t width = l->width;
    const uint32_t bytes = bytes_of(l->layout);
    if (l->kind == PAG_GREY && l->bits == 8U) {
        if (bytes == 3U) {
            for (uint32_t x = 0; x < width; ++x) {
                to[x] = from[(size_t)x * 3U];
            }
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                to[x] = from[(size_t)x * 4U];
            }
        }
        return !l->is_told || is_grey_row(from, width, bytes, may_have_alpha(l));
    }
    uint8_t *indices = (l->bits == 8U) ? to : room;
    const bool is_fine = (bytes == 3U) ? index_with(l, from, indices, 3) : index_with(l, from, indices, 4);
    if (l->bits != 8U) {
        pack_bits(room, width, l->bits);
        memcpy(to, room, l->row_bytes);
    }
    return is_fine;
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
        if (l->step <= 2U) { /* grey */
            q[l->step - 1U] = p[(l->step == 1U) ? 0 : 3];
            continue;
        }
        q[1] = p[1];
        q[2] = p[swaps ? 0 : 2];
        if (l->step == 4U) {
            q[3] = p[3];
        }
    }
}

/* These never leave this file, so how other compilers would pass them does not matter. */
#pragma GCC diagnostic ignored "-Wpsabi"

/* Some bytes, and what they are with 16 bits. Compilers do badly with more than a register of the processor holds. */
enum { AT_ONCE = PAG_X86 ? 16 : 8, PARTS = 16 / AT_ONCE };
typedef uint8_t narrow8 __attribute__((vector_size(AT_ONCE)));
typedef int16_t wide16 __attribute__((vector_size(2 * AT_ONCE)));

static inline __attribute__((always_inline)) wide16 load_wide(const uint8_t *p) {
    narrow8 v;
    memcpy(&v, p, sizeof v);
    return __builtin_convertvector(v, wide16);
}

/* What a filter looks at for them. */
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

/* How many bytes differ from both neighbours, and how many of them by little. */
typedef struct changes {
    size_t all, small;
} changes;

static inline __attribute__((always_inline)) void
count_changes(const uint8_t *restrict row, const uint8_t *restrict above, size_t size, size_t step, changes *c) {
    for (size_t i = step; i < size;) {
        const size_t end = (size - i < 240U) ? size : i + 240U;
        uint8_t part_all = 0;
        uint8_t part_small = 0;
        for (; i < end; ++i) {
            const uint8_t left = row[i - step];
            const uint8_t differs = (row[i] != left) & (row[i] != above[i]);
            const uint8_t far = (uint8_t)(row[i] - left + SMALL_STEP);
            part_all = (uint8_t)(part_all + differs);
            part_small = (uint8_t)(part_small + (differs & (far <= 2 * SMALL_STEP)));
        }
        c->all += part_all;
        c->small += part_small;
    }
}

/* The first bytes of a pixel, up to eight. */
static inline uint64_t load_bytes(const uint8_t *p, uint32_t bytes) {
    uint64_t v;
    memcpy(&v, p, 8);
    return pag_little64(v) << (64U - 8U * bytes);
}

/* A place in the table for each pair of pixels, which keeps a part of its key. */
typedef struct sight {
    uint16_t seen[1 << SEEN_BITS];
    uint32_t freq[256]; /* of bytes in pixels that neither repeat a neighbour nor have been seen */
    uint32_t total;
    uint64_t bits;
} sight;

/* Looks at pixels of a row from x to end, in bytes. A run of a neighbour or of pairs costs something where it begins. */
static inline __attribute__((always_inline)) void look_at(sight *s, const uint8_t *row, size_t line, bool is_first,
                                                          size_t x, size_t end, uint32_t step) {
    const uint32_t pair = (2U * step < FEW_BYTES) ? FEW_BYTES : (2U * step < 8U) ? 2U * step : 8U;
    const uint32_t seen_price = (step <= 2U) ? step * SEEN_BYTE_PRICE : SEEN_PRICE;
    uint64_t before = load_bytes(row + x - step, step);
    enum { NO_RUN, LEFT, ABOVE, SEEN } run = NO_RUN;
    for (; x < end; x += step) {
        const uint64_t here = load_bytes(row + x, step);
        const uint32_t was = run;
        if (here == before) {
            run = LEFT;
        } else if (!is_first && here == load_bytes(row + x - line, step)) {
            run = ABOVE;
        } else {
            const uint64_t key = load_bytes(row + x, pair) * UINT64_C(0x9E3779B97F4A7C15);
            uint16_t *place = &s->seen[key >> (64 - SEEN_BITS)];
            const uint16_t tag = (uint16_t)(key >> 32U | 1U);
            run = (*place == tag) ? SEEN : NO_RUN;
            *place = tag;
            for (uint32_t k = 0; run == NO_RUN && k < step; ++k) {
                s->freq[row[x + k]] += 1U;
                s->total += 1U;
            }
            s->bits += (run == SEEN) ? seen_price : 0U;
        }
        s->bits += (run != NO_RUN && run != was) ? RUN_PRICE : 0U;
        before = here;
    }
}

/*
 * About what rows will take, in sixteenths of a bit. Of long pieces only some parts are looked at, a few rows high and
 * each further to the right than the one above.
 */
static inline __attribute__((always_inline)) uint64_t estimate(const uint8_t *lines, uint32_t count, size_t line,
                                                               uint32_t step) {
    sight s = {0};
    const size_t behind = (step == 1U) ? FEW_BYTES - 1U : 1U; /* of a pair, so that the last pixels have none */
    const size_t all = (line - 1U) / step;
    const size_t pixels = (all > behind) ? all - behind : 0U;
    const size_t parts = 1U + count * line / LOOKED_BYTES;
    for (uint32_t y = 0; y < count; ++y) {
        const size_t part = y / PART_ROWS % parts;
        const size_t from = 1U + part * pixels / parts; /* the first pixel has none to its left */
        const size_t end = 1U + (part + 1U) * pixels / parts;
        if (from * step < end * step && pixels > 1U) {
            look_at(&s, lines + y * line + 1U, line, y == 0U, from * step, (end < pixels ? end : pixels) * step, step);
        }
    }
    for (uint32_t i = 0; i < 256U; ++i) {
        s.bits += (s.freq[i] != 0U)
                      ? (uint64_t)s.freq[i] * (uint32_t)(pag_logarithm(s.total) - pag_logarithm(s.freq[i]))
                      : 0U;
    }
    return s.bits;
}

/* Whether most samples of two bytes that change do so by little. Their lower bytes hardly ever equal a neighbour. */
static inline __attribute__((always_inline)) bool
is_deep_soft(const uint8_t *restrict row, const uint8_t *restrict above, size_t size, size_t step) {
    uint32_t changed = 0;
    uint32_t small = 0;
    for (size_t i = step; i + 1U < size; i += 2U) {
        const uint32_t v = pag_pair(row + i);
        const uint32_t left = pag_pair(row + i - step);
        const uint32_t differs = (v != left) & (v != pag_pair(above + i));
        changed += differs;
        small += differs & (v - left + SMALL_DEEP_STEP <= 2U * SMALL_DEEP_STEP);
    }
    return small * 2U > changed && small * 8U > size; /* a quarter of all, since screens repeat most of theirs */
}

/* The filter that leaves the smallest numbers in a part of the row. Of two bytes the upper one tells more. */
static inline __attribute__((always_inline)) pag_filter pick(const uint8_t *row, const uint8_t *above, size_t size,
                                                             size_t step, bool is_deep) {
    uint32_t cost[PAG_FILTERS] = {0};
    for (size_t i = step; i + 16U <= size;) {
        wide16 sum[PAG_FILTERS][PARTS] = {{{0}}};
        for (int n = 0; n < 128 * PARTS && i + 16U <= size; ++n) {
            const size_t part = (size_t)n % PARTS;
            const wide16 here = load_wide(row + i + part * AT_ONCE);
            const near around = load_near(row, above, i + part * AT_ONCE, step);
            i += (part == PARTS - 1U) ? 2U * SAMPLED : 0U;
            for (int f = PAG_SUB; f < PAG_FILTERS; ++f) {
                const wide16 rest = (here - guess((pag_filter)f, &around)) << 8 >> 8;
                const wide16 number = size_of(&rest);
                const wide16 is_large = number > LARGE;
                sum[f][part] += (number & ~is_large) | (LARGE & is_large);
            }
        }
        for (int f = PAG_SUB; f < PAG_FILTERS; ++f) {
            for (int k = 0; k < 16; ++k) {
                const int value = sum[f][k / AT_ONCE][k % AT_ONCE];
                cost[f] += (uint32_t)value * ((is_deep && k % 2 == 0) ? 8U : 1U);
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
    for (size_t i = step; i < size; i += AT_ONCE) {
        const near around = load_near(row, above, i, step);
        const wide16 v = load_wide(row + i) - guess(filter, &around);
        const narrow8 coded = __builtin_convertvector(v, narrow8);
        const size_t n = size - i;
        memcpy(out + i, &coded, (n < AT_ONCE) ? n : AT_ONCE);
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

static inline __attribute__((always_inline)) void filter_in_place(pag_filter filter, uint8_t *row, bool is_first,
                                                                  size_t size, size_t step, uint8_t *room) {
    if (filter != PAG_NONE) {
        const uint8_t behind = row[size]; /* the next row's filter */
        memcpy(room, row, size);
        filter_row(filter, room, is_first ? room : row - size - 1U, row, size, step);
        row[size] = behind;
    }
}

/* Whether deep rows want a filter is decided for each one. */
static inline __attribute__((always_inline)) void filter_deep(const pag_plan *l, uint32_t count, uint8_t *lines,
                                                              uint8_t *room) {
    const size_t size = l->row_bytes;
    const size_t line = size + 1U;
    pag_filter last = PAG_NONE;
    memset(room, 0, size); /* is above the first row, whose filter does not look up */
    for (uint32_t y = 0; y < count; ++y) {
        uint8_t *row = lines + y * line + 1U;
        const uint8_t *above = (y == 0U) ? room : row - line;
        pag_filter filter = PAG_NONE;
        if (is_deep_soft(row, above, size, l->step)) {
            filter = (y == 0U) ? PAG_SUB : pick(row, above, size, l->step, true);
        } else if (last != PAG_NONE && memcmp(row, above, size) == 0) {
            /* It repeats the one above only while that has no filter. Otherwise it becomes zeros. */
            filter = PAG_UP;
        }
        row[-1] = (uint8_t)filter;
        last = filter;
    }
    for (uint32_t y = count; y-- > 0U;) { /* from the bottom up, so that the row above still has its pixels */
        filter_in_place((pag_filter)lines[y * line], lines + y * line + 1U, y == 0U, size, l->step, room);
    }
}

/* Filters all rows, each as it suits it best. */
static inline __attribute__((always_inline)) void filter_all(const pag_plan *l, uint32_t count, uint8_t *lines,
                                                             uint8_t *room) {
    const size_t size = l->row_bytes;
    const size_t line = size + 1U;
    for (uint32_t y = count; y-- > 0U;) {
        uint8_t *row = lines + y * line + 1U;
        row[-1] = (uint8_t)((y == 0U) ? PAG_SUB : pick(row, row - line, size, l->step, false));
        filter_in_place((pag_filter)row[-1], row, y == 0U, size, l->step, room);
    }
}

/* How many pairs of bytes a filtered row has that differ from each other. */
static uint32_t count_pairs(const uint8_t *row, size_t size) {
    uint64_t seen[1024] = {0};
    for (size_t i = 0; i + 1U < size; ++i) {
        const uint32_t pair = row[i] | (uint32_t)row[i + 1U] << 8U;
        seen[pair >> 6U] |= UINT64_C(1) << (pair & 63U);
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < 1024U; ++i) {
        count += (uint32_t)__builtin_popcountll(seen[i]);
    }
    return count;
}

static inline __attribute__((always_inline)) void filter_alike(const pag_plan *l, uint32_t count, uint8_t *lines,
                                                               uint8_t *room) {
    const size_t size = l->row_bytes;
    const size_t line = size + 1U;
    uint8_t *coded = room + size + PAG_ROWS_BEHIND;
    for (uint32_t y = count; y-- > 0U;) {
        uint8_t *row = lines + y * line + 1U;
        pag_filter best = PAG_NONE;
        uint32_t least = count_pairs(row, size);
        for (int f = PAG_SUB; f < ((y == 0U) ? PAG_UP : PAG_FILTERS); ++f) {
            memcpy(coded, row, size);
            filter_row((pag_filter)f, row, (y == 0U) ? row : row - line, coded, size, l->step);
            const uint32_t pairs = count_pairs(coded, size);
            best = (pairs < least) ? (pag_filter)f : best;
            least = (pairs < least) ? pairs : least;
        }
        row[-1] = (uint8_t)best;
        filter_in_place(best, row, y == 0U, size, l->step, room);
    }
}

/* How many of the bytes that change do so by little, of 16. Of long pieces only some rows are looked at. */
static inline __attribute__((always_inline)) uint32_t softness(const pag_plan *l, uint32_t count, const uint8_t *lines,
                                                               uint8_t *room) {
    const size_t line = l->row_bytes + 1U;
    changes c = {0};
    memset(room, 0, l->row_bytes);
    count_changes(lines + 1, room, l->row_bytes, l->step, &c);
    for (uint32_t y = 1; y < count; y += (count >= 4U * COUNTED_ROWS) ? COUNTED_ROWS : 1U) {
        const uint8_t *row = lines + y * line + 1U;
        count_changes(row, row - line, l->row_bytes, l->step, &c);
    }
    return (c.all == 0U) ? 0U : (uint32_t)(16U * c.small / c.all);
}

/*
 * Screens and drawings repeat exact pixels, which copies find best in rows without a filter. In photographs and slopes
 * hardly anything repeats, and there a filter leaves small numbers. A piece gets one or the other for all of its rows;
 * where it is not plain to see which, both are tried. False when the rows have to be filled again without a filter.
 */
static inline __attribute__((always_inline)) bool filter_rows(const pag_plan *l, uint32_t count, uint8_t *lines,
                                                              uint8_t *room) {
    if (l->bits == 16U) {
        filter_deep(l, count, lines, room);
        return true;
    }
    const uint32_t soft = softness(l, count, lines, room);
    if (soft < LEAST_SOFT) {
        return true;
    }
    const size_t line = l->row_bytes + 1U;
    const bool is_sure = soft >= SURELY_SOFT && l->step > 1U;
    const uint64_t plain = is_sure ? 0U : estimate(lines, count, line, l->step);
    filter_all(l, count, lines, room);
    return is_sure || estimate(lines, count, line, l->step) / 20U * 21U < plain;
}

#if PAG_X86
static PAG_AVX2 bool filter_rows_avx2(const pag_plan *l, uint32_t count, uint8_t *lines, uint8_t *room) {
    return filter_rows(l, count, lines, room);
}

static PAG_AVX2 void filter_alike_avx2(const pag_plan *l, uint32_t count, uint8_t *lines, uint8_t *room) {
    filter_alike(l, count, lines, room);
}
#endif

/* Whether a row of a deep layout has nothing that the file leaves out because the colours do not need it. */
static bool is_as_told(const pag_plan *l, const uint8_t *from) {
    pag_facts facts = l->facts;
    pag_deep_look(&l->shape, from, 0, l->width, 1, &facts);
    return facts.is_narrow == l->facts.is_narrow && facts.is_opaque == l->facts.is_opaque &&
           facts.is_grey == l->facts.is_grey;
}

static bool fill_row(const pag_plan *l, const uint8_t *from, uint8_t *to, uint8_t *room) {
    const bool is_fine = !l->is_deep || !l->is_told || is_as_told(l, from);
    if (l->is_deep && !l->has_few_colours) {
        pag_deep_pack(&l->shape, from, l->width, l->kind, l->bits, to);
        return is_fine;
    }
    if (l->is_deep) {
        uint8_t *rgba = room + l->width + PAG_ROWS_BEHIND;
        pag_deep_narrow(&l->shape, from, l->width, rgba);
        from = rgba;
    }
    if (l->has_few_colours) {
        return index_row(l, from, to, room) && is_fine;
    }
    pack_row(l, from, to);
    return true;
}

uint64_t pag_rows_room(const pag_plan *l) {
    const uint64_t row = (l->row_bytes > l->width) ? l->row_bytes : l->width;
    const uint64_t other = (l->is_deep && l->has_few_colours) ? (uint64_t)l->width * 4U : row;
    return row + PAG_ROWS_BEHIND + ((other > row) ? other : row) + PAG_ROWS_BEHIND;
}

static bool fill_rows(const pag_plan *l, const uint8_t *pixels, size_t stride, uint32_t count, uint8_t *lines,
                      uint8_t *room) {
    bool is_fine = true;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t *to = lines + i * (l->row_bytes + 1U);
        to[0] = PAG_NONE;
        is_fine = fill_row(l, pixels + i * stride, to + 1, room) && is_fine;
    }
    return is_fine;
}

bool pag_rows_filter(const pag_plan *l, pag_way way, const uint8_t *pixels, size_t stride, uint32_t count,
                     uint8_t *lines, uint8_t *room) {
    const bool is_fine = fill_rows(l, pixels, stride, count, lines, room);
    /* What is near in a list of colours says nothing. */
    if (l->bits < 8U || l->kind == PAG_INDEXED || way == PAG_NO_FILTERS) {
        return is_fine;
    }
#if PAG_X86
    if (pag_cpu_has_avx2()) {
        if (way == PAG_ALIKE_FILTERS) {
            filter_alike_avx2(l, count, lines, room);
            return is_fine;
        }
        return filter_rows_avx2(l, count, lines, room) ? is_fine : fill_rows(l, pixels, stride, count, lines, room);
    }
#endif
    if (way == PAG_ALIKE_FILTERS) {
        filter_alike(l, count, lines, room);
        return is_fine;
    }
    return filter_rows(l, count, lines, room) ? is_fine : fill_rows(l, pixels, stride, count, lines, room);
}
