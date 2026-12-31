#include "unfilter.h"

#include <string.h>

#include "cpu.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
    ROWS = 4, /* that are restored at once */
    LAG = 2, /* pixels that each of them is behind the one above */
};

static inline uint8_t paeth(uint8_t left, uint8_t up, uint8_t corner) {
    const int to_left = (up > corner) ? up - corner : corner - up;
    const int to_up = (left > corner) ? left - corner : corner - left;
    const int both = left + up - 2 * corner;
    const int to_corner = (both < 0) ? -both : both;
    return (to_left <= to_up && to_left <= to_corner) ? left : (to_up <= to_corner) ? up : corner;
}

static void unfilter_plainly(pag_filter filter, uint8_t *row, const uint8_t *above, size_t size, size_t step) {
    const size_t first = (size < step) ? size : step; /* bytes with nothing to the left */
    switch (filter) {
    case PAG_SUB:
        for (size_t i = first; i < size; ++i) {
            row[i] = (uint8_t)(row[i] + row[i - step]);
        }
        break;
    case PAG_UP:
        for (size_t i = 0; i < size; ++i) {
            row[i] = (uint8_t)(row[i] + above[i]);
        }
        break;
    case PAG_AVERAGE:
        for (size_t i = 0; i < first; ++i) {
            row[i] = (uint8_t)(row[i] + (above[i] >> 1U));
        }
        for (size_t i = first; i < size; ++i) {
            row[i] = (uint8_t)(row[i] + ((row[i - step] + above[i]) >> 1U));
        }
        break;
    case PAG_PAETH:
        for (size_t i = 0; i < first; ++i) {
            row[i] = (uint8_t)(row[i] + above[i]);
        }
        for (size_t i = first; i < size; ++i) {
            row[i] = (uint8_t)(row[i] + paeth(row[i - step], above[i], above[i - step]));
        }
        break;
    case PAG_NONE:
    case PAG_FILTERS:
        break;
    }
}

#if PAG_X86
/* The last three filters for pixels of 3 to 8 bytes, up to where 8 bytes would go too far. Returns how many bytes. */
static PAG_AVX2 size_t unfilter_pixels(pag_filter filter, uint8_t *row, const uint8_t *above, size_t size,
                                       size_t step) {
    __m128i left = _mm_setzero_si128();
    __m128i corner = left;
    size_t i = 0;
    for (; i + 8U <= size; i += step) {
        const __m128i coded = _mm_loadl_epi64((const __m128i *)(const void *)(row + i));
        const __m128i up = _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i *)(const void *)(above + i)));
        __m128i guess = _mm_srli_epi16(_mm_add_epi16(left, up), 1);
        if (filter == PAG_PAETH) {
            const __m128i part = _mm_sub_epi16(_mm_add_epi16(corner, _mm_add_epi16(corner, corner)), up);
            const __m128i bound = _mm_sub_epi16(part, left);
            const __m128i low = _mm_min_epi16(left, up);
            const __m128i high = _mm_max_epi16(left, up);
            guess = _mm_blendv_epi8(low, corner, _mm_cmpgt_epi16(high, bound));
            guess = _mm_blendv_epi8(high, guess, _mm_cmpgt_epi16(bound, low));
        }
        left = _mm_add_epi8(_mm_cvtepu8_epi16(coded), guess);
        corner = up;
        /* Of the bytes behind the pixel, those that stood there are written back. */
        const uint64_t made = (uint64_t)_mm_cvtsi128_si64(_mm_packus_epi16(left, left));
        const uint64_t keep = (step == 8U) ? 0U : UINT64_MAX << (8U * step);
        const uint64_t was = (uint64_t)_mm_cvtsi128_si64(coded);
        const uint64_t both = (made & ~keep) | (was & keep);
        memcpy(row + i, &both, 8);
    }
    return i;
}
#endif

void pag_unfilter(pag_filter filter, uint8_t *row, const uint8_t *above, size_t size, size_t step) {
#if PAG_X86
    if ((filter == PAG_AVERAGE || filter == PAG_PAETH) && step >= 3U && pag_cpu_has_avx2()) {
        const size_t done = unfilter_pixels(filter, row, above, size, step);
        for (size_t i = done; i < size; ++i) {
            const uint8_t left = (i >= step) ? row[i - step] : 0U;
            const uint8_t corner = (i >= step) ? above[i - step] : 0U;
            const uint32_t half = ((uint32_t)left + above[i]) >> 1U;
            row[i] = (uint8_t)(row[i] + (filter == PAG_AVERAGE ? half : paeth(left, above[i], corner)));
        }
        return;
    }
#endif
    unfilter_plainly(filter, row, above, size, step);
}

uint64_t pag_unfilter_room(uint32_t width) {
    return ((uint64_t)width * 4U + 1U) * 2U + PAG_ROWS_MORE; /* rows of zeros, and rows that nobody wants */
}

bool pag_can_unfilter_rows(void) {
    return pag_cpu_has_avx2();
}

#if PAG_X86
/* Where the bytes of four pixels in the caller's order come from. Without a fourth one it is zero. */
static PAG_AVX2 __m128i order_of(const pag_move *m) {
    uint8_t order[16];
    for (uint32_t i = 0; i < 16U; ++i) {
        const uint32_t k = i % 4U;
        const uint32_t colour = (m->is_swapped && k < 3U) ? 2U - k : k;
        const uint32_t place = (m->from_bytes >= 3U) ? colour : (k < 3U) ? 0U : 1U;
        order[i] = (place < m->from_bytes) ? (uint8_t)(i / 4U * m->from_bytes + place) : 0x80U;
    }
    return _mm_loadu_si128((const __m128i *)(const void *)order);
}

/* How bytes are moved, twice the same for the halves of a register: from the file, from finished pixels, and to them. */
typedef struct orders {
    __m256i from, above, to;
    __m256i always; /* what is set in every pixel */
} orders;

static PAG_AVX2 orders orders_of(const pag_move *m) {
    const __m128i four = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m128i above = _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    const __m128i to = _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
    return (orders){
        .from = _mm256_broadcastsi128_si256(order_of(m)),
        .above = _mm256_broadcastsi128_si256((m->to_bytes == 3U) ? above : four),
        .to = _mm256_broadcastsi128_si256((m->to_bytes == 3U) ? to : four),
        .always = _mm256_set1_epi32(m->is_opaque ? (int)0xFF000000U : 0),
    };
}

static PAG_AVX2 inline __m128i low_half(__m256i v) {
    return _mm256_castsi256_si128(v);
}

static PAG_AVX2 inline __m128i load(const uint8_t *p) {
    return _mm_loadu_si128((const __m128i *)(const void *)p);
}

static PAG_AVX2 inline __m256i load_two(const uint8_t *low, const uint8_t *high) {
    return _mm256_inserti128_si256(_mm256_castsi128_si256(load(low)), load(high), 1);
}

/* The values around four pixels, one in each row, with 16 bits a byte. */
typedef struct around {
    __m256i left; /* the finished pixels of the last step, or zero where the filter does not look at them */
    __m256i last, before; /* those of the last two steps */
    __m256i corner;
} around;

typedef struct lanes {
    __m256i has_left, has_up, has_corner, is_average;
} lanes;

/* What differs between groups of rows, and is known when the code for them is made. */
typedef struct traits {
    uint32_t from_bytes, to_bytes;
    bool has_average; /* some row has the third filter */
    bool is_all_left; /* every row looks to the left */
} traits;

/*
 * One step: a pixel of each row. The fourth filter takes the smaller neighbour when the corner is far above both, the
 * larger one when it is far below, and the corner in between. Without corner and up, or corner and left, the choice
 * falls on what remains. Between left and the next one there are only five instructions in a row.
 */
static PAG_AVX2 inline __attribute__((always_inline)) __m256i restore_step(around *a, const lanes *l, __m256i coded,
                                                                           __m128i above, traits t) {
    const __m256i up = _mm256_blend_epi32(_mm256_permute4x64_epi64(a->before, _MM_SHUFFLE(2, 1, 0, 0)),
                                          _mm256_castsi128_si256(_mm_cvtepu8_epi16(above)), 3);
    const __m256i u = _mm256_and_si256(up, l->has_up);
    const __m256i c = _mm256_and_si256(a->corner, l->has_corner);
    const __m256i part = _mm256_sub_epi16(_mm256_add_epi16(c, _mm256_add_epi16(c, c)), u);
    const __m256i bound = _mm256_sub_epi16(part, a->left);
    const __m256i low = _mm256_min_epi16(a->left, u);
    const __m256i high = _mm256_max_epi16(a->left, u);
    __m256i guess = _mm256_blendv_epi8(low, c, _mm256_cmpgt_epi16(high, bound));
    guess = _mm256_blendv_epi8(high, guess, _mm256_cmpgt_epi16(bound, low));
    if (t.has_average) {
        guess = _mm256_blendv_epi8(guess, _mm256_srli_epi16(_mm256_add_epi16(a->left, u), 1), l->is_average);
    }
    const __m256i made = _mm256_add_epi8(coded, guess); /* the upper half of each lane stays zero */
    a->corner = up;
    a->before = a->last;
    a->last = made;
    a->left = t.is_all_left ? made : _mm256_and_si256(made, l->has_left);
    return made;
}

typedef struct four_rows {
    const uint8_t *from[ROWS];
    uint8_t *to[ROWS];
    const uint8_t *above;
} four_rows;

/* Four steps, whose pixels stand where r says in each row. It reads and writes 16 bytes there. */
static PAG_AVX2 inline __attribute__((always_inline)) void restore_steps(const four_rows *r, around *a, const lanes *l,
                                                                         const orders *o, traits t) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i even = _mm256_shuffle_epi8(load_two(r->from[0], r->from[2]), o->from);
    const __m256i odd = _mm256_shuffle_epi8(load_two(r->from[1], r->from[3]), o->from);
    const __m256i first = _mm256_unpacklo_epi32(even, odd);
    const __m256i second = _mm256_unpackhi_epi32(even, odd);
    const __m256i coded[4] = {_mm256_unpacklo_epi8(first, zero), _mm256_unpackhi_epi8(first, zero),
                              _mm256_unpacklo_epi8(second, zero), _mm256_unpackhi_epi8(second, zero)};
    __m256i made[4];
    for (uint32_t i = 0; i < 4U; ++i) {
        int above;
        memcpy(&above, r->above + (size_t)i * t.to_bytes, 4);
        made[i] = restore_step(a, l, coded[i], _mm_cvtsi32_si128(above), t);
    }
    const __m256 early = _mm256_castsi256_ps(_mm256_or_si256(_mm256_packus_epi16(made[0], made[1]), o->always));
    const __m256 late = _mm256_castsi256_ps(_mm256_or_si256(_mm256_packus_epi16(made[2], made[3]), o->always));
    __m256i out[2] = {_mm256_castps_si256(_mm256_shuffle_ps(early, late, _MM_SHUFFLE(2, 0, 2, 0))),
                      _mm256_castps_si256(_mm256_shuffle_ps(early, late, _MM_SHUFFLE(3, 1, 3, 1)))};
    for (uint32_t k = 0; k < 2U; ++k) {
        out[k] = (t.to_bytes == 3U) ? _mm256_shuffle_epi8(out[k], o->to) : out[k];
        _mm_storeu_si128((__m128i *)(void *)r->to[k], _mm256_castsi256_si128(out[k]));
        _mm_storeu_si128((__m128i *)(void *)r->to[k + 2U], _mm256_extracti128_si256(out[k], 1));
    }
}

/* Four steps near an end of the rows, where not all of them have a pixel. The missing ones are zeros. */
static PAG_AVX2 inline __attribute__((always_inline)) void
restore_edge(const four_rows *r, around *a, const lanes *l, const orders *o, traits t, uint32_t width, uint32_t step) {
    uint8_t from[ROWS][16] = {{0}};
    uint8_t to[ROWS][16];
    uint8_t above[16] = {0};
    four_rows edge = {.above = above};
    uint32_t first[ROWS]; /* pixel of each row that is there, among the four */
    uint32_t end[ROWS];
    for (uint32_t k = 0; k < ROWS; ++k) {
        edge.from[k] = from[k];
        edge.to[k] = to[k];
        const uint32_t behind = k * LAG;
        first[k] = (behind > step) ? behind - step : 0U;
        end[k] = (width + behind > step) ? width + behind - step : 0U;
        end[k] = (end[k] < 4U) ? end[k] : 4U;
        for (uint32_t i = first[k]; i < end[k]; ++i) {
            memcpy(from[k] + (size_t)i * t.from_bytes, r->from[k] + (size_t)(step + i - behind) * t.from_bytes,
                   t.from_bytes);
        }
    }
    for (uint32_t i = 0; i < end[0]; ++i) {
        memcpy(above + (size_t)i * t.to_bytes, r->above + (size_t)(step + i) * t.to_bytes, t.to_bytes);
    }
    restore_steps(&edge, a, l, o, t);
    for (uint32_t k = 0; k < ROWS; ++k) {
        for (uint32_t i = first[k]; i < end[k]; ++i) {
            memcpy(r->to[k] + (size_t)(step + i - k * LAG) * t.to_bytes, to[k] + (size_t)i * t.to_bytes, t.to_bytes);
        }
    }
}

static PAG_AVX2 inline __attribute__((always_inline)) void
restore_four_as(uint32_t width, const orders *o, const four_rows *r, const lanes *l, traits t) {
    enum { LEAD = (ROWS - 1) * LAG };
    around a = {_mm256_setzero_si256(), _mm256_setzero_si256(), _mm256_setzero_si256(), _mm256_setzero_si256()};
    uint32_t step = 0;
    for (; step < LEAD; step += 4U) {
        restore_edge(r, &a, l, o, t, width, step);
    }
    for (; step + 6U <= width; step += 4U) { /* up to two pixels more than four are touched */
        four_rows now = {.above = r->above + (size_t)step * t.to_bytes};
        for (uint32_t k = 0; k < ROWS; ++k) {
            now.from[k] = r->from[k] + (size_t)(step - k * LAG) * t.from_bytes;
            now.to[k] = r->to[k] + (size_t)(step - k * LAG) * t.to_bytes;
        }
        restore_steps(&now, &a, l, o, t);
    }
    for (; step < width + LEAD; step += 4U) {
        restore_edge(r, &a, l, o, t, width, step);
    }
}

typedef void (*restore)(uint32_t width, const orders *o, const four_rows *r, const lanes *l);

#define RESTORE(NAME, FROM, TO, AVERAGE, LEFT)                                                                         \
    static PAG_AVX2 void NAME(uint32_t width, const orders *o, const four_rows *r, const lanes *l) {                   \
        restore_four_as(width, o, r, l, (traits){FROM, TO, AVERAGE, LEFT});                                            \
    }
#define RESTORES(FROM, TO)                                                                                             \
    RESTORE(restore_##FROM##_##TO, FROM, TO, false, false)                                                             \
    RESTORE(restore_##FROM##_##TO##_left, FROM, TO, false, true)                                                       \
    RESTORE(restore_##FROM##_##TO##_any, FROM, TO, true, false)
#define THEM(FROM, TO) {restore_##FROM##_##TO, restore_##FROM##_##TO##_left, restore_##FROM##_##TO##_any}
RESTORES(1, 3)
RESTORES(1, 4)
RESTORES(2, 3)
RESTORES(2, 4)
RESTORES(3, 3)
RESTORES(3, 4)
RESTORES(4, 3)
RESTORES(4, 4)
static const restore restores[4][2][3] = {
    {THEM(1, 3), THEM(1, 4)}, {THEM(2, 3), THEM(2, 4)}, {THEM(3, 3), THEM(3, 4)}, {THEM(4, 3), THEM(4, 4)}};

/* filters are those of the rows. */
static PAG_AVX2 void restore_four(const pag_move *m, const orders *o, const four_rows *r, const uint8_t *filters) {
    uint64_t left[ROWS];
    uint64_t up[ROWS];
    uint64_t corner[ROWS];
    uint64_t average[ROWS];
    bool has_average = false;
    bool is_all_left = true;
    for (int k = 0; k < ROWS; ++k) {
        const uint8_t filter = filters[k];
        average[k] = (filter == PAG_AVERAGE) ? UINT64_MAX : 0U;
        corner[k] = (filter == PAG_PAETH) ? UINT64_MAX : 0U;
        left[k] = average[k] | corner[k] | ((filter == PAG_SUB) ? UINT64_MAX : 0U);
        up[k] = average[k] | corner[k] | ((filter == PAG_UP) ? UINT64_MAX : 0U);
        has_average = has_average || filter == PAG_AVERAGE;
        is_all_left = is_all_left && left[k] != 0U;
    }
    const lanes l = {
        .has_left = _mm256_loadu_si256((const __m256i *)(const void *)left),
        .has_up = _mm256_loadu_si256((const __m256i *)(const void *)up),
        .has_corner = _mm256_loadu_si256((const __m256i *)(const void *)corner),
        .is_average = _mm256_loadu_si256((const __m256i *)(const void *)average),
    };
    restores[m->from_bytes - 1U][m->to_bytes - 3U][has_average ? 2 : is_all_left ? 1 : 0](m->width, o, r, &l);
}

/* Up to four pixels of a row with one of the first three filters. left is the one before, four times. */
static PAG_AVX2 void restore_few(const pag_move *m, const orders *o, pag_filter filter, const uint8_t *from,
                                 const uint8_t *above, uint8_t *to, uint32_t count, __m128i left) {
    uint8_t few[2][16] = {{0}};
    memcpy(few[0], from, (size_t)count * m->from_bytes);
    memcpy(few[1], above, (size_t)count * m->to_bytes);
    __m128i v = _mm_shuffle_epi8(load(few[0]), low_half(o->from));
    if (filter == PAG_UP) {
        v = _mm_add_epi8(v, _mm_shuffle_epi8(load(few[1]), low_half(o->above)));
    } else if (filter == PAG_SUB) {
        v = _mm_add_epi8(v, _mm_slli_si128(v, 4));
        v = _mm_add_epi8(_mm_add_epi8(v, _mm_slli_si128(v, 8)), left);
    }
    v = _mm_shuffle_epi8(_mm_or_si128(v, low_half(o->always)), low_half(o->to));
    _mm_storeu_si128((__m128i *)(void *)few[0], v);
    memcpy(to, few[0], (size_t)count * m->to_bytes);
}

/* The pixels of such a row in eights and fours, up to one or two before the end. Returns how many. */
static PAG_AVX2 uint32_t add_left(const pag_move *m, const orders *o, const uint8_t *from, uint8_t *to, __m128i *left) {
    const __m128i order = low_half(o->from);
    const __m128i order_to = low_half(o->to);
    const __m128i always = low_half(o->always);
    uint32_t x = 0;
    for (; x + 6U <= m->width; x += 4U) {
        __m128i v = _mm_shuffle_epi8(load(from + (size_t)x * m->from_bytes), order);
        v = _mm_add_epi8(v, _mm_slli_si128(v, 4));
        v = _mm_add_epi8(_mm_add_epi8(v, _mm_slli_si128(v, 8)), *left);
        *left = _mm_shuffle_epi32(v, _MM_SHUFFLE(3, 3, 3, 3));
        v = _mm_shuffle_epi8(_mm_or_si128(v, always), order_to);
        _mm_storeu_si128((__m128i *)(void *)(to + (size_t)x * m->to_bytes), v);
    }
    return x;
}

static PAG_AVX2 inline __attribute__((always_inline)) uint32_t add_above(const pag_move *m, const orders *o,
                                                                         const uint8_t *from, const uint8_t *above,
                                                                         uint8_t *to, bool is_up) {
    const size_t f = (size_t)m->from_bytes * 4U;
    const size_t t = (size_t)m->to_bytes * 4U;
    uint32_t x = 0;
    for (; x + 10U <= m->width; x += 8U, from += 2U * f, above += 2U * t, to += 2U * t) {
        __m256i v = _mm256_shuffle_epi8(load_two(from, from + f), o->from);
        if (is_up) {
            v = _mm256_add_epi8(v, _mm256_shuffle_epi8(load_two(above, above + t), o->above));
        }
        v = _mm256_or_si256(v, o->always);
        if (m->to_bytes == 3U) {
            v = _mm256_shuffle_epi8(v, o->to);
            _mm_storeu_si128((__m128i *)(void *)to, _mm256_castsi256_si128(v));
            _mm_storeu_si128((__m128i *)(void *)(to + t), _mm256_extracti128_si256(v, 1));
        } else {
            _mm256_storeu_si256((__m256i *)(void *)to, v);
        }
    }
    return x;
}

/* A row whose filter is one of the first three, which needs no other row at the same time. */
static PAG_AVX2 void restore_one(const pag_move *m, const orders *o, pag_filter filter, const uint8_t *from,
                                 const uint8_t *above, uint8_t *to) {
    if (filter == PAG_NONE && m->from_bytes == m->to_bytes && !m->is_swapped && (m->to_bytes == 3U || !m->is_opaque)) {
        memcpy(to, from, (size_t)m->width * m->to_bytes);
        return;
    }
    __m128i left = _mm_setzero_si128();
    uint32_t x = (filter == PAG_SUB)  ? add_left(m, o, from, to, &left)
                 : (filter == PAG_UP) ? add_above(m, o, from, above, to, true)
                                      : add_above(m, o, from, above, to, false);
    while (x < m->width) {
        const uint32_t count = (m->width - x < 4U) ? m->width - x : 4U;
        restore_few(m, o, filter, from + (size_t)x * m->from_bytes, above + (size_t)x * m->to_bytes,
                    to + (size_t)x * m->to_bytes, count, left);
        x += count;
        if (x < m->width) {
            uint32_t last = 0;
            memcpy(&last, to + (size_t)(x - 1U) * m->to_bytes, m->to_bytes);
            left = _mm_set1_epi32((int)last);
        }
    }
}

static PAG_AVX2 bool restore_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above,
                                  uint8_t *pixels, size_t stride, uint8_t *room) {
    const size_t line = (size_t)m->width * m->from_bytes + 1U;
    const size_t half = (size_t)m->width * 4U + 1U;
    const orders o = orders_of(m);
    memset(room, 0, half);
    above = (above != NULL) ? above : room;
    for (uint32_t y = 0; y < count;) {
        const uint8_t *row = rows + y * line;
        uint8_t *to = pixels + y * stride;
        if (row[0] >= PAG_FILTERS) {
            return false;
        }
        if (row[0] <= PAG_UP) {
            restore_one(m, &o, (pag_filter)row[0], row + 1, above, to);
            above = to;
            y += 1U;
            continue;
        }
        four_rows r = {.above = above};
        uint8_t filters[ROWS];
        for (uint32_t k = 0; k < ROWS; ++k) {
            const bool is_there = y + k < count;
            const uint8_t *from = is_there ? row + k * line : room;
            filters[k] = from[0];
            r.from[k] = from + 1;
            r.to[k] = is_there ? to + k * stride : room + half;
            if (filters[k] >= PAG_FILTERS) {
                return false;
            }
        }
        restore_four(m, &o, &r, filters);
        y += ROWS;
        above = to + (ROWS - 1U) * stride;
    }
    return true;
}

bool pag_unfilter_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above, uint8_t *pixels,
                       size_t stride, uint8_t *room) {
    return restore_rows(m, rows, count, above, pixels, stride, room);
}
#else
bool pag_unfilter_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above, uint8_t *pixels,
                       size_t stride, uint8_t *room) {
    (void)m, (void)rows, (void)count, (void)above, (void)pixels, (void)stride, (void)room;
    return false;
}
#endif
