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
    *f = (pag_form){.head = h, .shape = pag_shape_of(layout), .is_deep = pag_is_deep(layout)};
    f->to_bytes = pag_shape_bytes(&f->shape);
    if (h->bits > (uint32_t)f->shape.bits || (pag_shape_is_grey(&f->shape) && !pag_is_grey(h))) {
        return false;
    }
    if (f->is_deep) {
        return true;
    }
    f->is_blue_first = layout == PAGELLA_BGRA || layout == PAGELLA_BGRX || layout == PAGELLA_BGR;
    f->is_opaque = layout == PAGELLA_RGB || layout == PAGELLA_BGR || layout == PAGELLA_RGBX || layout == PAGELLA_BGRX;
    if (h->bits == 8U && (h->kind == PAG_RGBA || (h->kind == PAG_RGB && (!h->has_key || f->is_opaque)))) {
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
