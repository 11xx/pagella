#ifndef PT_ROWS_IN_H
#define PT_ROWS_IN_H

#include "chunks.h"
#include "unfilter.h"

/* How rows of a file become rows of the caller. */
typedef struct pt_form {
    const pt_head *head;
    pt_move move; /* its from_bytes is 0 unless rows can go straight into pixels */
    uint32_t to_bytes; /* of a pixel */
    bool is_blue_first, is_opaque;
    uint32_t map[256]; /* the pixel in memory for each value of a single sample of up to 8 bits */
} pt_form;

/* False when the layout does not have as many bits as the file. */
bool pt_form_make(pt_form *f, const pt_head *head, pngtrial_layout layout);

/* Turns a row without filter into pixels. */
void pt_row_place(const pt_form *f, const uint8_t *row, uint32_t width, uint8_t *pixels);

#endif
