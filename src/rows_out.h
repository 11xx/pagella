#ifndef PAG_ROWS_OUT_H
#define PAG_ROWS_OUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "layout.h"

enum {
    PAG_PLACE_BITS = 11,
    PAG_ROWS_BEHIND = 64, /* bytes behind rows that may be read and written */
};

/* How a picture's pixels stand in the file. */
typedef struct pag_plan {
    pagella_layout layout; /* of the rows that are given, or RGBA for a deep one, whose rows become that on the way */
    bool is_deep;
    pag_shape shape; /* these are for a deep layout */
    pag_facts facts;
    uint32_t width;
    pag_kind kind;
    uint32_t bits;
    size_t row_bytes; /* without the byte of the filter */
    uint32_t step; /* bytes of a pixel, or 1 */
    bool has_few_colours, is_opaque; /* so far */
    bool is_looked_at, is_grey;
    bool has_key; /* one colour is clear wherever it stands, and all others are full */
    uint32_t key_colour; /* red at the bottom, alpha 0 at the top */
    bool is_told; /* the caller named the colours, and there may still be others */
    uint32_t colour_count; /* for indexed and grey pictures */
    uint32_t colours[256]; /* red at the bottom, alpha at the top */
    uint32_t spare; /* the place of one among them that no pixel has, to be taken later, or 0 */
    /* Where to find the index of a colour: places hold it and 1, or 0 while they are free. */
    uint32_t key[1 << PAG_PLACE_BITS];
    uint16_t place[1 << PAG_PLACE_BITS];
} pag_plan;

/* An ICC profile is for colours or for grey, and the file has to have the same. */
typedef enum pag_profile {
    PAG_NO_PROFILE = 0,
    PAG_RGB_PROFILE,
    PAG_GREY_PROFILE, /* only with a layout of grey */
} pag_profile;

/*
 * Finds the shortest kind that keeps all pixels exact: begins, looks at rows as often as there are some, as far as it
 * takes, and ends. room is for four bytes a pixel.
 */
void pag_plan_begin(pag_plan *plan, pagella_layout layout, uint32_t width);
/* Begins with only what the layout says, for rows that cannot be looked at. */
void pag_plan_assume(pag_plan *plan, pagella_layout layout, uint32_t width);
void pag_plan_look(pag_plan *plan, const uint8_t *pixels, size_t stride, uint32_t rows, uint8_t *room);
void pag_plan_end(pag_plan *plan, pag_profile profile);
/* What the chunks of the list of colours take in the file, and the same picture without one, for a plan that has ended. */
size_t pag_plan_list_bytes(const pag_plan *plan);
void pag_plan_drop_list(pag_plan *plan, pag_profile profile);

/*
 * For pictures that share a list of colours, whose order must not change. A place is kept spare for a colour that may be
 * needed later, if it has none and the list has room. It can take the place, and give it back before others come. Pixels
 * take it, too, but only when all other places are taken.
 */
void pag_plan_keep_spare(pag_plan *plan, uint32_t colour);
bool pag_plan_take_spare(pag_plan *plan, uint32_t colour);
void pag_plan_free_spare(pag_plan *plan, uint32_t place);
/* Forgets it if it is the last one, for a list that is complete. */
void pag_plan_drop_spare(pag_plan *plan);

/* Codes rows as a kind of 8 bits. */
void pag_plan_use(pag_plan *plan, uint32_t width, pag_kind kind);

/* How filters are chosen. */
typedef enum pag_way {
    PAG_QUICK_FILTERS = 0,
    PAG_NO_FILTERS,
    PAG_ALIKE_FILTERS, /* each row gets the one that leaves the fewest different pairs of bytes */
} pag_way;

/*
 * Turns rows into those of the file, each behind the byte of its filter. The first one is filtered as if nothing were
 * above it. lines have 64 bytes to spare behind, and room is as large as the function behind this one says. False when
 * a pixel has a colour that the plan has not seen and the file cannot hold.
 */
bool pag_rows_filter(const pag_plan *plan, pag_way way, const uint8_t *pixels, size_t stride, uint32_t count,
                     uint8_t *lines, uint8_t *room);
uint64_t pag_rows_room(const pag_plan *plan);

#endif
