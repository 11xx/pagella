#ifndef PAG_ROWS_IN_H
#define PAG_ROWS_IN_H

#include "chunks.h"
#include "layout.h"
#include "unfilter.h"

/* How rows of a file become rows of the caller. */
typedef struct pag_form {
    const pag_head *head;
    pag_shape shape; /* of the layout */
    bool is_deep;
    pag_move move; /* its from_bytes is 0 unless rows can go straight into pixels */
    uint32_t to_bytes; /* of a pixel */
    bool is_blue_first, is_opaque;
    uint32_t map[256]; /* the pixel in memory for each value of a single sample of up to 8 bits */
} pag_form;

/* False when the layout does not have as many bits as the file, or no colours when that has some. */
bool pag_form_make(pag_form *f, const pag_head *head, pagella_layout layout);

/* Turns a row without filter into pixels. */
void pag_row_place(const pag_form *f, const uint8_t *row, uint32_t width, uint8_t *pixels);

#endif
