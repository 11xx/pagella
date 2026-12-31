#include "rows_in.h"

#include <string.h>

#include "cpu.h"

#if PAG_X86
#include <immintrin.h>
#endif

/* The order of bytes that the caller wants. */
static uint32_t order(const pag_form *f, const uint8_t rgba[4]) {
    const uint32_t alpha = f->is_opaque ? 255U : rgba[3];
    const uint8_t bytes[4] = {rgba[f->is_blue_first ? 2 : 0], rgba[1], rgba[f->is_blue_first ? 0 : 2], (uint8_t)alpha};
    uint32_t pixel;
    memcpy(&pixel, bytes, 4);
    return pixel;
}

static void make_map(pag_form *f) {
    const pag_head *h = f->head;
    const uint32_t values = 1U << h->bits;
    const uint32_t colours = (h->kind == PAG_INDEXED) ? h->colour_count : values;
    for (uint32_t i = 0; i < colours; ++i) {
        const uint8_t value = (uint8_t)(i * (255U / (values - 1U)));
        const uint8_t grey[4] = {value, value, value, (h->has_key && h->key[0] == i) ? 0U : 255U};
        f->map[i] = order(f, (h->kind == PAG_INDEXED) ? h->colours[i] : grey);
    }
    const uint32_t none = order(f, (const uint8_t[4]){0, 0, 0, 255});
    for (uint32_t i = colours; i < values; ++i) { /* what an index means that no colour has */
        f->map[i] = none;
    }
}

bool pag_form_make(pag_form *f, const pag_head *h, pagella_layout layout) {
    *f = (pag_form){.head = h, .shape = pag_shape_of(layout), .is_deep = pag_is_deep(layout)};
    f->to_bytes = pag_shape_bytes(&f->shape);
    if (!pag_layout_holds(&f->shape, h)) {
        return false;
    }
    if (f->is_deep) {
        return true;
    }
    f->is_blue_first = layout == PAGELLA_BGRA || layout == PAGELLA_BGRX || layout == PAGELLA_BGR;
    f->is_opaque = layout == PAGELLA_RGB || layout == PAGELLA_BGR || layout == PAGELLA_RGBX || layout == PAGELLA_BGRX;
    const uint32_t samples = pag_samples(h->kind);
    if (h->bits == 8U && h->kind != PAG_INDEXED && (!h->has_key || f->is_opaque)) {
        f->move = (pag_move){
            .width = h->width,
            .from_bytes = samples,
            .to_bytes = f->to_bytes,
            .is_swapped = f->is_blue_first,
            .is_opaque = f->is_opaque || samples % 2U != 0U,
        };
    }
    if (h->bits <= 8U && samples == 1U) {
        make_map(f);
    }
    return true;
}

#if PAG_X86
/* Pixels of 1, 2 or 4 bits, 16 at a time, into four bytes each. Returns how many. */
static PAG_AVX2 uint32_t map_few(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *to) {
    const uint32_t bits = f->head->bits;
    /* A table for each byte of a pixel, instead of one for whole pixels. */
    uint8_t planes[4][16] = {{0}};
    for (uint32_t i = 0; i < 1U << bits; ++i) {
        uint8_t pixel[4];
        memcpy(pixel, &f->map[i], 4);
        for (uint32_t k = 0; k < 4U; ++k) {
            planes[k][i] = pixel[k];
        }
    }
    __m128i table[4];
    for (uint32_t k = 0; k < 4U; ++k) {
        table[k] = _mm_loadu_si128((const __m128i *)(const void *)planes[k]);
    }
    uint32_t x = 0;
    for (; x + 16U <= width; x += 16U, row += 2U * bits, to += 64) {
        uint64_t packed = 0;
        memcpy(&packed, row, 2U * bits);
        __m128i v = _mm_cvtsi64_si128((long long)packed);
        for (int half = 4; half >= (int)bits; half /= 2) { /* each byte becomes two of half the bits */
            const __m128i mask = _mm_set1_epi8((char)((1 << half) - 1));
            v = _mm_unpacklo_epi8(_mm_and_si128(_mm_srli_epi16(v, half), mask), _mm_and_si128(v, mask));
        }
        const __m128i a = _mm_shuffle_epi8(table[0], v);
        const __m128i b = _mm_shuffle_epi8(table[1], v);
        const __m128i c = _mm_shuffle_epi8(table[2], v);
        const __m128i d = _mm_shuffle_epi8(table[3], v);
        const __m256i ab = _mm256_set_m128i(_mm_unpackhi_epi8(a, b), _mm_unpacklo_epi8(a, b));
        const __m256i cd = _mm256_set_m128i(_mm_unpackhi_epi8(c, d), _mm_unpacklo_epi8(c, d));
        const __m256i low = _mm256_unpacklo_epi16(ab, cd);
        const __m256i high = _mm256_unpackhi_epi16(ab, cd);
        _mm256_storeu_si256((__m256i *)(void *)to, _mm256_permute2x128_si256(low, high, 0x20));
        _mm256_storeu_si256((__m256i *)(void *)(to + 32), _mm256_permute2x128_si256(low, high, 0x31));
    }
    return x;
}
#endif

/* Up to 8 bits, one sample a pixel. */
static void place_mapped(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *to) {
    const uint32_t bits = f->head->bits;
    const uint32_t mask = (1U << bits) - 1U;
    const uint32_t bytes = f->to_bytes;
    uint32_t x = 0;
    if (bits == 8U && bytes == 4U) {
        for (; x < width; ++x) {
            memcpy(to + (size_t)x * 4U, &f->map[row[x]], 4);
        }
    } else if (bits == 8U) { /* a byte too many, but for the last pixel */
        for (; x + 1U < width; ++x) {
            memcpy(to + (size_t)x * 3U, &f->map[row[x]], 4);
        }
    }
#if PAG_X86
    else if (bytes == 4U && pag_cpu_has_avx2()) {
        x = map_few(f, row, width, to);
    }
#endif
    for (; x < width; ++x) {
        const uint64_t bit = (uint64_t)x * bits;
        const uint32_t value = (uint32_t)row[bit / 8U] >> (8U - bits - (uint32_t)(bit & 7U)) & mask;
        memcpy(to + (size_t)x * bytes, &f->map[value], bytes);
    }
}

static void place_samples(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *to) {
    const pag_head *h = f->head;
    const uint32_t samples = pag_samples(h->kind);
    const bool is_grey = h->kind == PAG_GREY_ALPHA;
    for (uint32_t x = 0; x < width; ++x) {
        const uint8_t *p = row + (size_t)x * samples;
        uint8_t rgba[4] = {p[0], p[is_grey ? 0 : 1], p[is_grey ? 0 : 2], 255};
        if (samples % 2U == 0U) {
            rgba[3] = p[samples - 1U];
        } else if (h->has_key && p[0] == h->key[0] && p[1] == h->key[1] && p[2] == h->key[2]) {
            rgba[3] = 0;
        }
        const uint32_t pixel = order(f, rgba);
        memcpy(to + (size_t)x * f->to_bytes, &pixel, f->to_bytes);
    }
}

void pag_row_place(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *pixels) {
    if (f->is_deep) {
        pag_deep_place(&f->shape, f->head, row, width, pixels);
    } else if (pag_samples(f->head->kind) != 1U) {
        place_samples(f, row, width, pixels);
    } else {
        place_mapped(f, row, width, pixels);
    }
}
