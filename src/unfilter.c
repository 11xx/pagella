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

void pag_unfilter(pag_filter filter, uint8_t *row, const uint8_t *above, size_t size, size_t step) {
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

size_t pag_unfilter_room(uint32_t width) {
    return (size_t)width * 4U * 2U + 2U; /* rows of zeros, and rows that nobody wants */
}

bool pag_can_unfilter_rows(void) {
    return pag_cpu_has_avx2();
}

#if PAG_X86
static PAG_AVX2 inline uint32_t load_pixel(const uint8_t *p, uint32_t bytes) {
    uint32_t v = 0;
    memcpy(&v, p, bytes);
    return v;
}

/* How the bytes of four pixels become those of the caller. */
static PAG_AVX2 inline __m128i order_of(const pag_move *m) {
    return m->is_swapped ? _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15)
                         : _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
}

/* The values around four pixels, one in each row, with 16 bits a byte. */
typedef struct around {
    __m256i left, before; /* the finished pixels of the last two steps */
    __m256i corner;
} around;

typedef struct lanes {
    __m256i has_left, has_up, has_corner, is_average;
} lanes;

/*
 * One step: a pixel of each row, whose coded bytes are in coded. Without corner and up, or corner and left, the choice
 * of the fourth filter always falls on what remains, so it does for all but the average.
 */
static PAG_AVX2 inline __attribute__((always_inline)) __m128i restore_step(around *a, const lanes *l, __m128i coded,
                                                                           uint32_t above, bool has_average) {
    const __m256i first = _mm256_castsi128_si256(_mm_cvtepu8_epi16(_mm_cvtsi32_si128((int)above)));
    const __m256i up = _mm256_blend_epi32(_mm256_permute4x64_epi64(a->before, _MM_SHUFFLE(2, 1, 0, 0)), first, 3);
    const __m256i u = _mm256_and_si256(up, l->has_up);
    const __m256i c = _mm256_and_si256(a->corner, l->has_corner);
    const __m256i x = _mm256_and_si256(a->left, l->has_left);
    const __m256i to_left = _mm256_sub_epi16(u, c);
    const __m256i to_up = _mm256_sub_epi16(x, c);
    const __m256i far_left = _mm256_abs_epi16(to_left);
    const __m256i far_up = _mm256_abs_epi16(to_up);
    const __m256i far_corner = _mm256_abs_epi16(_mm256_add_epi16(to_left, to_up));
    const __m256i least = _mm256_min_epi16(_mm256_min_epi16(far_left, far_up), far_corner);
    __m256i guess = _mm256_blendv_epi8(c, u, _mm256_cmpeq_epi16(least, far_up));
    guess = _mm256_blendv_epi8(guess, x, _mm256_cmpeq_epi16(least, far_left));
    if (has_average) {
        guess = _mm256_blendv_epi8(guess, _mm256_srli_epi16(_mm256_add_epi16(x, u), 1), l->is_average);
    }
    const __m256i sum = _mm256_add_epi16(_mm256_cvtepu8_epi16(coded), guess);
    a->corner = up;
    a->before = a->left;
    a->left = _mm256_and_si256(sum, _mm256_set1_epi16(255));
    return _mm_packus_epi16(_mm256_castsi256_si128(a->left), _mm256_extracti128_si256(a->left, 1));
}

typedef struct four_rows {
    const uint8_t *from[ROWS]; /* behind the filters */
    uint8_t *to[ROWS];
    const uint8_t *above;
} four_rows;

/* A step near an end of the rows, where not all of them have a pixel. */
static PAG_AVX2 void restore_edge(const pag_move *m, const four_rows *r, around *a, const lanes *l, uint32_t t) {
    uint32_t coded[ROWS] = {0};
    for (uint32_t k = 0; k < ROWS; ++k) {
        if (t >= k * LAG && t - k * LAG < m->width) {
            coded[k] = load_pixel(r->from[k] + (size_t)(t - k * LAG) * m->from_bytes, m->from_bytes);
        }
    }
    const uint32_t above = (t < m->width) ? load_pixel(r->above + (size_t)t * m->to_bytes, m->to_bytes) : 0U;
    const __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)coded), order_of(m));
    __m128i made = restore_step(a, l, v, above, true);
    made = m->is_opaque ? _mm_or_si128(made, _mm_set1_epi32((int)0xFF000000U)) : made;
    _mm_storeu_si128((__m128i *)(void *)coded, made);
    for (uint32_t k = 0; k < ROWS; ++k) {
        if (t >= k * LAG && t - k * LAG < m->width) {
            memcpy(r->to[k] + (size_t)(t - k * LAG) * m->to_bytes, &coded[k], m->to_bytes);
        }
    }
}

static PAG_AVX2 inline void store_pixel(uint8_t *to, int pixel) {
    memcpy(to, &pixel, 4);
}

/* The steps in which each row has a pixel that is not its last, so that a byte more may be read and written. */
static PAG_AVX2 inline __attribute__((always_inline)) void restore_middle(const four_rows *r, around *a, const lanes *l,
                                                                          uint32_t width, __m128i order, __m128i always,
                                                                          uint32_t from_bytes, uint32_t to_bytes,
                                                                          bool has_average) {
    const uint8_t *f0 = r->from[0] + (size_t)(3U * LAG) * from_bytes;
    const uint8_t *f1 = r->from[1] + (size_t)(2U * LAG) * from_bytes;
    const uint8_t *f2 = r->from[2] + (size_t)(1U * LAG) * from_bytes;
    const uint8_t *f3 = r->from[3];
    uint8_t *t0 = r->to[0] + (size_t)(3U * LAG) * to_bytes;
    uint8_t *t1 = r->to[1] + (size_t)(2U * LAG) * to_bytes;
    uint8_t *t2 = r->to[2] + (size_t)(1U * LAG) * to_bytes;
    uint8_t *t3 = r->to[3];
    const uint8_t *above = r->above + (size_t)(3U * LAG) * to_bytes;
    around now = *a;
    for (size_t i = 0, n = width - 1U - 3U * LAG; i < n; ++i) {
        const size_t f = i * from_bytes;
        const size_t t = i * to_bytes;
        __m128i coded = _mm_cvtsi32_si128((int)load_pixel(f0 + f, 4));
        coded = _mm_insert_epi32(coded, (int)load_pixel(f1 + f, 4), 1);
        coded = _mm_insert_epi32(coded, (int)load_pixel(f2 + f, 4), 2);
        coded = _mm_insert_epi32(coded, (int)load_pixel(f3 + f, 4), 3);
        const __m128i made = _mm_or_si128(
            restore_step(&now, l, _mm_shuffle_epi8(coded, order), load_pixel(above + t, 4), has_average), always);
        store_pixel(t0 + t, _mm_cvtsi128_si32(made));
        store_pixel(t1 + t, _mm_extract_epi32(made, 1));
        store_pixel(t2 + t, _mm_extract_epi32(made, 2));
        store_pixel(t3 + t, _mm_extract_epi32(made, 3));
    }
    *a = now;
}

static PAG_AVX2 void restore_four(const pag_move *m, const four_rows *r) {
    uint64_t left[ROWS];
    uint64_t up[ROWS];
    uint64_t corner[ROWS];
    uint64_t average[ROWS];
    bool has_average = false;
    for (int k = 0; k < ROWS; ++k) {
        const uint8_t filter = r->from[k][-1];
        average[k] = (filter == PAG_AVERAGE) ? UINT64_MAX : 0U;
        corner[k] = (filter == PAG_PAETH) ? UINT64_MAX : 0U;
        left[k] = average[k] | corner[k] | ((filter == PAG_SUB) ? UINT64_MAX : 0U);
        up[k] = average[k] | corner[k] | ((filter == PAG_UP) ? UINT64_MAX : 0U);
        has_average = has_average || filter == PAG_AVERAGE;
    }
    const lanes l = {
        .has_left = _mm256_loadu_si256((const __m256i *)(const void *)left),
        .has_up = _mm256_loadu_si256((const __m256i *)(const void *)up),
        .has_corner = _mm256_loadu_si256((const __m256i *)(const void *)corner),
        .is_average = _mm256_loadu_si256((const __m256i *)(const void *)average),
    };
    around a = {_mm256_setzero_si256(), _mm256_setzero_si256(), _mm256_setzero_si256()};
    const uint32_t lead = (ROWS - 1U) * LAG;
    uint32_t t = 0;
    for (; t < lead; ++t) {
        restore_edge(m, r, &a, &l, t);
    }
    if (m->width > lead + 1U) {
        const __m128i order = order_of(m);
        const __m128i always = _mm_set1_epi32(m->is_opaque ? (int)0xFF000000U : 0);
#define MIDDLE(FROM, TO, AVERAGE) restore_middle(r, &a, &l, m->width, order, always, FROM, TO, AVERAGE)
        if (m->from_bytes == 3U) {
            if (m->to_bytes == 3U) {
                has_average ? MIDDLE(3, 3, true) : MIDDLE(3, 3, false);
            } else {
                has_average ? MIDDLE(3, 4, true) : MIDDLE(3, 4, false);
            }
        } else if (m->to_bytes == 3U) {
            MIDDLE(4, 3, true);
        } else {
            has_average ? MIDDLE(4, 4, true) : MIDDLE(4, 4, false);
        }
        t = m->width - 1U;
    }
    for (; t < m->width + lead; ++t) {
        restore_edge(m, r, &a, &l, t);
    }
}

/* Moves a row that is not filtered, or leaves the fourth byte of one that is for later. */
static PAG_AVX2 void move_row(const pag_move *m, const uint8_t *from, uint8_t *to, bool is_opaque) {
    const uint32_t fb = m->from_bytes;
    const uint32_t tb = m->to_bytes;
    uint32_t x = 0;
    if (fb == tb && !m->is_swapped && (tb == 3U || !m->is_opaque)) {
        memcpy(to, from, (size_t)m->width * tb);
        return;
    }
    if (tb == 4U) {
        const int8_t f = (int8_t)fb;
        const __m256i pixels = _mm256_setr_epi8(
            0, 1, 2, 3, f, (int8_t)(f + 1), (int8_t)(f + 2), (int8_t)(f + 3), (int8_t)(2 * f), (int8_t)(2 * f + 1),
            (int8_t)(2 * f + 2), (int8_t)(2 * f + 3), (int8_t)(3 * f), (int8_t)(3 * f + 1), (int8_t)(3 * f + 2),
            (int8_t)(3 * f + 3), 0, 1, 2, 3, f, (int8_t)(f + 1), (int8_t)(f + 2), (int8_t)(f + 3), (int8_t)(2 * f),
            (int8_t)(2 * f + 1), (int8_t)(2 * f + 2), (int8_t)(2 * f + 3), (int8_t)(3 * f), (int8_t)(3 * f + 1),
            (int8_t)(3 * f + 2), (int8_t)(3 * f + 3));
        const __m256i order = _mm256_shuffle_epi8(pixels, _mm256_broadcastsi128_si256(order_of(m)));
        const __m256i keep = _mm256_set1_epi32(m->is_opaque ? 0x00FFFFFF : -1);
        const __m256i always = _mm256_set1_epi32(is_opaque ? (int)0xFF000000U : 0);
        for (; x + 10U <= m->width; x += 8U) {
            const uint8_t *p = from + (size_t)x * fb;
            const __m256i v =
                _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)p)),
                                        _mm_loadu_si128((const __m128i *)(const void *)(p + (size_t)4U * fb)), 1);
            const __m256i moved = _mm256_and_si256(_mm256_shuffle_epi8(v, order), keep);
            _mm256_storeu_si256((__m256i *)(void *)(to + (size_t)x * 4U), _mm256_or_si256(moved, always));
        }
    }
    for (; x < m->width; ++x) {
        uint32_t v = load_pixel(from + (size_t)x * fb, fb);
        v = m->is_swapped ? (v & 0xFF00FF00U) | (v >> 16U & 255U) | (v & 255U) << 16U : v;
        v = (m->is_opaque ? v & 0x00FFFFFFU : v) | (is_opaque ? 0xFF000000U : 0U);
        memcpy(to + (size_t)x * tb, &v, tb);
    }
}

static PAG_AVX2 void add_row(const pag_move *m, const uint8_t *above, uint8_t *to) {
    const size_t size = (size_t)m->width * m->to_bytes;
    const bool is_opaque = m->is_opaque && m->to_bytes == 4U;
    const __m256i always = _mm256_set1_epi32(is_opaque ? (int)0xFF000000U : 0);
    size_t i = 0;
    for (; i + 32U <= size; i += 32U) {
        const __m256i sum = _mm256_add_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(to + i)),
                                            _mm256_loadu_si256((const __m256i *)(const void *)(above + i)));
        _mm256_storeu_si256((__m256i *)(void *)(to + i), _mm256_or_si256(sum, always));
    }
    for (; i < size; ++i) {
        to[i] = (is_opaque && i % 4U == 3U) ? 255U : (uint8_t)(to[i] + above[i]);
    }
}

bool pag_unfilter_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above, uint8_t *pixels,
                       size_t stride, uint8_t *room) {
    const size_t line = (size_t)m->width * m->from_bytes + 1U;
    const size_t half = (size_t)m->width * 4U + 1U;
    memset(room, 0, half);
    above = (above != NULL) ? above : room;
    for (uint32_t y = 0; y < count;) {
        const uint8_t *row = rows + y * line;
        uint8_t *to = pixels + y * stride;
        if (row[0] >= PAG_FILTERS) {
            return false;
        }
        if (row[0] == PAG_NONE || row[0] == PAG_UP) {
            move_row(m, row + 1, to, m->is_opaque && row[0] == PAG_NONE);
            if (row[0] == PAG_UP) {
                add_row(m, above, to);
            }
            above = to;
            y += 1U;
            continue;
        }
        four_rows r = {.above = above};
        for (uint32_t k = 0; k < ROWS; ++k) {
            const bool is_there = y + k < count;
            r.from[k] = (is_there ? row + k * line : room) + 1;
            r.to[k] = is_there ? to + k * stride : room + half;
            if (r.from[k][-1] >= PAG_FILTERS) {
                return false;
            }
        }
        restore_four(m, &r);
        y += ROWS;
        above = to + (ROWS - 1U) * stride;
    }
    return true;
}
#else
bool pag_unfilter_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above, uint8_t *pixels,
                       size_t stride, uint8_t *room) {
    (void)m, (void)rows, (void)count, (void)above, (void)pixels, (void)stride, (void)room;
    return false;
}
#endif
