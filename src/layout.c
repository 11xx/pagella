#include "layout.h"

#include <string.h>

pag_shape pag_shape_of(pagella_layout layout) {
    enum { NO = PAG_NOWHERE };
    static const pag_shape shapes[PAG_LAYOUTS] = {
        [PAGELLA_RGB] = {8, 3, {0, 1, 2, NO}},          [PAGELLA_RGBA] = {8, 4, {0, 1, 2, 3}},
        [PAGELLA_RGBX] = {8, 4, {0, 1, 2, NO}},         [PAGELLA_BGRA] = {8, 4, {2, 1, 0, 3}},
        [PAGELLA_BGRX] = {8, 4, {2, 1, 0, NO}},         [PAGELLA_BGR] = {8, 3, {2, 1, 0, NO}},
        [PAGELLA_GREY] = {8, 1, {0, 0, 0, NO}},         [PAGELLA_GREY_ALPHA] = {8, 2, {0, 0, 0, 1}},
        [PAGELLA_RGB16] = {16, 3, {0, 1, 2, NO}},       [PAGELLA_RGBA16] = {16, 4, {0, 1, 2, 3}},
        [PAGELLA_BGRA16] = {16, 4, {2, 1, 0, 3}},       [PAGELLA_GREY16] = {16, 1, {0, 0, 0, NO}},
        [PAGELLA_GREY_ALPHA16] = {16, 2, {0, 0, 0, 1}},
    };
    return shapes[layout];
}

/* Sample i in the byte order of the machine, at any address. */
static inline uint32_t load16(const uint8_t *p, size_t i) {
    uint16_t v;
    memcpy(&v, p + i * 2U, 2);
    return v;
}

static inline void store16(uint8_t *p, size_t i, uint32_t v) {
    const uint16_t half = (uint16_t)v;
    memcpy(p + i * 2U, &half, 2);
}

static inline uint32_t load(const uint8_t *p, size_t i, uint32_t bits) {
    return (bits == 16U) ? load16(p, i) : p[i];
}

static bool is_row_narrow(const uint8_t *row, size_t samples) {
    uint32_t differs = 0;
    for (size_t i = 0; i < samples; ++i) {
        const uint32_t v = load16(row, i);
        differs |= (v >> 8U) ^ (v & 255U);
    }
    return differs == 0U;
}

static bool is_row_opaque(const uint8_t *row, uint32_t width, const pag_shape *s) {
    uint32_t all = 65535;
    for (size_t x = 0; x < width; ++x) {
        all &= load(row, x * s->samples + s->place[3], s->bits);
    }
    return all == ((s->bits == 16U) ? 65535U : 255U);
}

static bool is_row_grey(const uint8_t *row, uint32_t width, uint32_t samples) {
    uint32_t differs = 0;
    for (size_t x = 0; x < width; ++x) {
        const uint32_t green = load16(row, x * samples + 1U);
        differs |= (load16(row, x * samples) ^ green) | (load16(row, x * samples + 2U) ^ green);
    }
    return differs == 0U;
}

void pag_deep_look(const pag_shape *s, const uint8_t *pixels, size_t stride, uint32_t width, uint32_t rows,
                   pag_facts *f) {
    f->is_grey = f->is_grey || pag_shape_is_grey(s);
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t *row = pixels + y * stride;
        f->is_narrow = f->is_narrow && (s->bits == 8U || is_row_narrow(row, (size_t)width * s->samples));
        f->is_opaque = f->is_opaque && (!pag_shape_has_alpha(s) || is_row_opaque(row, width, s));
        f->is_grey = f->is_grey && (pag_shape_is_grey(s) || is_row_grey(row, width, s->samples));
    }
}

void pag_deep_narrow(const pag_shape *s, const uint8_t *row, uint32_t width, uint8_t *rgba) {
    const uint32_t down = s->bits - 8U;
    for (size_t x = 0; x < width; ++x) {
        const size_t at = x * s->samples;
        for (uint32_t k = 0; k < 3U; ++k) {
            rgba[x * 4U + k] = (uint8_t)(load(row, at + s->place[k], s->bits) >> down);
        }
        const uint32_t alpha = pag_shape_has_alpha(s) ? load(row, at + s->place[3], s->bits) >> down : 255U;
        rgba[x * 4U + 3U] = (uint8_t)alpha;
    }
}

/* Swaps the bytes of each sample, which is all that rows of one order need. */
static void swap_row(const uint8_t *from, size_t samples, uint8_t *to) {
    for (size_t i = 0; i < samples; ++i) {
        const uint32_t v = load16(from, i);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        store16(to, i, v);
#else
        store16(to, i, v >> 8U | v << 8U);
#endif
    }
}

void pag_deep_pack(const pag_shape *s, const uint8_t *row, uint32_t width, pag_kind kind, uint32_t bits, uint8_t *to) {
    const uint32_t samples = pag_samples(kind);
    if (bits == 16U && samples == s->samples && s->place[0] == 0U) {
        swap_row(row, (size_t)width * samples, to);
        return;
    }
    const bool is_grey = samples <= 2U;
    const uint8_t from[4] = {s->place[0], is_grey ? s->place[3] : s->place[1], s->place[2], s->place[3]};
    const uint32_t down = (s->bits == 16U && bits == 8U) ? 8U : 0U;
    for (size_t x = 0; x < width; ++x) {
        for (uint32_t k = 0; k < samples; ++k, to += bits / 8U) {
            const uint32_t v = load(row, x * s->samples + from[k], s->bits) >> down;
            to[0] = (uint8_t)(v >> (bits - 8U));
            if (bits == 16U) {
                to[1] = (uint8_t)v;
            }
        }
    }
}

/* A pixel of a file as red, green, blue and alpha, with as many bits as it has, but at least 8. */
static inline void pixel_at(const pag_head *h, const uint8_t *row, size_t x, uint32_t rgba[4]) {
    const uint32_t samples = pag_samples(h->kind);
    if (h->bits < 8U || h->kind == PAG_INDEXED) {
        const uint64_t bit = (uint64_t)x * h->bits;
        const uint32_t most = (1U << h->bits) - 1U;
        const uint32_t v = (uint32_t)row[bit / 8U] >> (8U - h->bits - (uint32_t)(bit & 7U)) & most;
        for (uint32_t k = 0; k < 4U; ++k) { /* an index that no colour has is black */
            rgba[k] = (h->kind != PAG_INDEXED) ? v * (255U / most) : (k == 3U) ? 255U : 0U;
            rgba[k] = (h->kind == PAG_INDEXED && v < h->colour_count) ? h->colours[v][k] : rgba[k];
        }
        if (h->kind == PAG_GREY) {
            rgba[3] = (h->has_key && v == h->key[0]) ? 0U : 255U;
        }
        return;
    }
    const uint32_t bytes = h->bits / 8U;
    const uint8_t *p = row + x * samples * bytes;
    const uint32_t next = (samples >= 3U) ? 1U : 0U;
    for (uint32_t k = 0; k < 3U; ++k) {
        rgba[k] = (bytes == 2U) ? pag_pair(p + (size_t)k * next * 2U) : p[k * next];
    }
    const uint8_t *alpha = p + (size_t)(samples - 1U) * bytes;
    rgba[3] = (samples % 2U != 0U) ? (1U << h->bits) - 1U : (bytes == 2U) ? pag_pair(alpha) : alpha[0];
    if (h->has_key && rgba[0] == h->key[0] && (h->kind == PAG_GREY || (rgba[1] == h->key[1] && rgba[2] == h->key[2]))) {
        rgba[3] = 0;
    }
}

void pag_deep_place(const pag_shape *s, const pag_head *h, const uint8_t *row, uint32_t width, uint8_t *to) {
    const uint32_t samples = pag_samples(h->kind);
    if (h->bits == 16U && samples == s->samples && s->place[0] == 0U) {
        swap_row(row, (size_t)width * samples, to);
        return;
    }
    if (h->kind == PAG_GREY && h->bits == 8U && s->samples == 1U && s->bits == 8U) {
        memcpy(to, row, width);
        return;
    }
    const uint32_t more = (s->bits == 16U && h->bits < 16U) ? 257U : 1U;
    for (size_t x = 0; x < width; ++x) {
        uint32_t rgba[4];
        pixel_at(h, row, x, rgba);
        for (uint32_t k = 0; k < 4U; ++k) {
            if (s->place[k] != PAG_NOWHERE && s->bits == 16U) {
                store16(to, x * s->samples + s->place[k], rgba[k] * more);
            } else if (s->place[k] != PAG_NOWHERE) {
                to[x * s->samples + s->place[k]] = (uint8_t)rgba[k];
            }
        }
    }
}

void pag_shape_convert(const pag_shape *from, const uint8_t *row, uint32_t width, const pag_shape *to, uint8_t *made) {
    if (memcmp(from, to, sizeof *to) == 0) {
        memcpy(made, row, (size_t)width * pag_shape_bytes(to));
        return;
    }
    const uint32_t more = (to->bits > from->bits) ? 257U : 1U;
    const uint32_t down = (to->bits < from->bits) ? 8U : 0U;
    for (size_t x = 0; x < width; ++x) {
        for (uint32_t k = 0; k < 4U; ++k) {
            const bool is_full = k == 3U && !pag_shape_has_alpha(from);
            const uint32_t v =
                is_full ? 65535U >> (16U - from->bits) : load(row, x * from->samples + from->place[k], from->bits);
            /* A fourth sample that means nothing is full too. */
            const uint32_t place = (to->place[k] != PAG_NOWHERE || to->samples < 4U) ? to->place[k] : 3U;
            if (place != PAG_NOWHERE) {
                const uint32_t w = (to->place[k] != PAG_NOWHERE) ? (v >> down) * more : 65535U >> (16U - to->bits);
                if (to->bits == 16U) {
                    store16(made, x * to->samples + place, w);
                } else {
                    made[x * to->samples + place] = (uint8_t)w;
                }
            }
        }
    }
}

bool pag_layout_holds(const pag_shape *s, const pag_head *h) {
    return h->bits <= s->bits && (!pag_shape_is_grey(s) || pag_is_grey(h));
}
