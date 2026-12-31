#ifndef PAG_LAYOUT_H
#define PAG_LAYOUT_H

#include "chunks.h"

enum {
    PAG_LAYOUTS = PAGELLA_GREY_ALPHA16 + 1,
    PAG_NOWHERE = 255,
};

/* How the pixels of a layout stand in memory. */
typedef struct pag_shape {
    uint8_t bits; /* of a sample: 8 or 16 */
    uint8_t samples; /* of a pixel */
    uint8_t place[4]; /* of red, green, blue and alpha among them, or PAG_NOWHERE */
} pag_shape;

/* A layout that exists. */
pag_shape pag_shape_of(pagella_layout layout);

static inline uint32_t pag_shape_bytes(const pag_shape *s) {
    return (uint32_t)s->samples * s->bits / 8U;
}

static inline bool pag_shape_is_grey(const pag_shape *s) {
    return s->samples <= 2U;
}

static inline bool pag_shape_has_alpha(const pag_shape *s) {
    return s->place[3] != PAG_NOWHERE;
}

/* The layouts of grey and those of 16 bits, which have ways of their own into a file and out of it. */
static inline bool pag_is_deep(pagella_layout layout) {
    return layout >= PAGELLA_GREY;
}

/* What is known of the pixels that are written. */
typedef struct pag_facts {
    bool is_narrow; /* all low bytes repeat the high ones, so that 8 bits are enough */
    bool is_opaque, is_grey;
} pag_facts;

/* Looks at rows of a deep layout; what turns out not to be so stays so. */
void pag_deep_look(const pag_shape *s, const uint8_t *pixels, size_t stride, uint32_t width, uint32_t rows,
                   pag_facts *facts);

/* Makes a row one of red, green, blue and alpha with 8 bits, out of the high bytes. */
void pag_deep_narrow(const pag_shape *s, const uint8_t *row, uint32_t width, uint8_t *rgba);

/* Makes a row one of a file with 8 or 16 bits, of any kind but by index. */
void pag_deep_pack(const pag_shape *s, const uint8_t *row, uint32_t width, pag_kind kind, uint32_t bits, uint8_t *to);

/* Whether a layout has as many bits as a file, and colours when that has some. */
bool pag_layout_holds(const pag_shape *s, const pag_head *head);

/* Turns a row of one layout into another one. What means nothing becomes full. */
void pag_shape_convert(const pag_shape *from, const uint8_t *row, uint32_t width, const pag_shape *to, uint8_t *made);

/* Makes a row of a file, without its filter, one of a deep layout that can hold it. */
void pag_deep_place(const pag_shape *s, const pag_head *head, const uint8_t *row, uint32_t width, uint8_t *to);

#endif
