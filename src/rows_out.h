#ifndef PAG_ROWS_OUT_H
#define PAG_ROWS_OUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chunks.h"

enum {
    PAG_PLACE_BITS = 11,
};

/* How a picture's pixels stand in the file. */
typedef struct pag_plan {
    const pagella_picture *picture;
    pag_kind kind;
    uint32_t bits;
    size_t row_bytes; /* without the byte of the filter */
    uint32_t step; /* bytes of a pixel, or 1 */
    uint32_t colour_count; /* for indexed and grey pictures */
    uint32_t colours[256]; /* red at the bottom, alpha at the top */
    /* Where to find the index of a colour: places hold it and 1, or 0 while they are free. */
    uint32_t key[1 << PAG_PLACE_BITS];
    uint16_t place[1 << PAG_PLACE_BITS];
} pag_plan;

/* Looks at all pixels as far as it takes to find the shortest kind that keeps them exact. */
void pag_plan_make(pag_plan *plan, const pagella_picture *picture);

/* Makes grey pictures indexed ones, whose colours are red, green and blue. */
void pag_plan_avoid_grey(pag_plan *plan);

/*
 * Turns rows into those of the file, each behind the byte of its filter. The first one is filtered as if nothing were
 * above it. room is for one row, or a byte
 * for each pixel if that is more, and like lines it has 64 bytes to spare behind.
 */
void pag_rows_filter(const pag_plan *plan, uint32_t y, uint32_t count, uint8_t *lines, uint8_t *room);

#endif
