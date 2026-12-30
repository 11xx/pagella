#include "rows_in.h"

#include <string.h>

static uint32_t order(const pag_form *f, const uint8_t rgba[4]) {
    const uint32_t alpha = f->is_opaque ? 255U : rgba[3];
    const uint8_t bytes[4] = {rgba[f->is_blue_first ? 2 : 0], rgba[1], rgba[f->is_blue_first ? 0 : 2], (uint8_t)alpha};
    uint32_t pixel;
    memcpy(&pixel, bytes, 4);
    return pixel;
}

bool pag_form_make(pag_form *f, const pag_head *h, pagella_layout layout) {
    const bool is_wide = layout == PAGELLA_RGBA16;
    if (h->bits == 16U && !is_wide) {
        return false;
    }
    *f = (pag_form){.head = h};
    f->to_bytes = is_wide ? 8U : (layout == PAGELLA_RGB || layout == PAGELLA_BGR) ? 3U : 4U;
    f->is_blue_first = layout == PAGELLA_BGRA || layout == PAGELLA_BGRX || layout == PAGELLA_BGR;
    f->is_opaque = layout == PAGELLA_RGB || layout == PAGELLA_BGR || layout == PAGELLA_RGBX || layout == PAGELLA_BGRX;
    if (h->bits == 8U && !is_wide && (h->kind == PAG_RGBA || (h->kind == PAG_RGB && (!h->has_key || f->is_opaque)))) {
        f->move = (pag_move){
            .width = h->width,
            .from_bytes = (h->kind == PAG_RGB) ? 3U : 4U,
            .to_bytes = f->to_bytes,
            .is_swapped = f->is_blue_first,
            .is_opaque = f->is_opaque || h->kind == PAG_RGB,
        };
    }
    const uint32_t values = (h->bits <= 8U) ? 1U << h->bits : 0U;
    for (uint32_t i = 0; i < values; ++i) {
        uint8_t rgba[4] = {0, 0, 0, 255}; /* what an index means that no colour has */
        if (h->kind == PAG_INDEXED && i < h->colour_count) {
            memcpy(rgba, h->colours[i], 4);
        } else if (h->kind == PAG_GREY) {
            memset(rgba, (int)(i * 255U / (values - 1U)), 3);
            rgba[3] = (h->has_key && h->key[0] == i) ? 0U : 255U;
        }
        f->map[i] = order(f, rgba);
    }
    return true;
}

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
    for (; x < width; ++x) {
        const uint64_t bit = (uint64_t)x * bits;
        const uint32_t value = (uint32_t)row[bit / 8U] >> (8U - bits - (uint32_t)(bit & 7U)) & mask;
        memcpy(to + (size_t)x * bytes, &f->map[value], bytes);
    }
}

/* Sample i of a row, with 8 or 16 bits. */
static uint32_t sample(const uint8_t *row, uint64_t i, uint32_t bits) {
    return (bits == 16U) ? (uint32_t)row[2U * i] << 8U | row[2U * i + 1U] : row[i];
}

static void place_samples(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *to) {
    const pag_head *h = f->head;
    const uint32_t samples = pag_samples(h->kind);
    const bool is_grey = h->kind == PAG_GREY || h->kind == PAG_GREY_ALPHA;
    const uint32_t most = (h->bits == 16U) ? 65535U : 255U;
    for (uint32_t x = 0; x < width; ++x) {
        uint32_t v[4];
        for (uint32_t k = 0; k < 3U; ++k) {
            v[k] = sample(row, (uint64_t)x * samples + (is_grey ? 0U : k), h->bits);
        }
        v[3] = (samples % 2U == 0U) ? sample(row, (uint64_t)x * samples + samples - 1U, h->bits) : most;
        if (h->has_key && v[0] == h->key[0] && (is_grey || (v[1] == h->key[1] && v[2] == h->key[2]))) {
            v[3] = 0;
        }
        if (f->to_bytes == 8U) {
            uint16_t wide[4];
            for (uint32_t k = 0; k < 4U; ++k) {
                wide[k] = (uint16_t)((h->bits == 16U) ? v[k] : v[k] * 257U);
            }
            memcpy(to + (size_t)x * 8U, wide, 8);
        } else {
            const uint8_t rgba[4] = {(uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3]};
            const uint32_t pixel = order(f, rgba);
            memcpy(to + (size_t)x * f->to_bytes, &pixel, f->to_bytes);
        }
    }
}

void pag_row_place(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *pixels) {
    if (f->head->bits > 8U || pag_samples(f->head->kind) != 1U) {
        place_samples(f, row, width, pixels);
        return;
    }
    if (f->to_bytes != 8U) {
        place_mapped(f, row, width, pixels);
        return;
    }
    /* Into the front half first, then wider from the end. */
    pag_form narrow = *f;
    narrow.to_bytes = 4;
    place_mapped(&narrow, row, width, pixels);
    for (uint32_t x = width; x-- > 0U;) {
        uint16_t wide[4];
        for (uint32_t k = 0; k < 4U; ++k) {
            wide[k] = (uint16_t)(pixels[(size_t)x * 4U + k] * 257U);
        }
        memcpy(pixels + (size_t)x * 8U, wide, 8);
    }
}
