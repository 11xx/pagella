#ifndef PAG_UNFILTER_H
#define PAG_UNFILTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum pag_filter {
    PAG_NONE = 0,
    PAG_SUB,
    PAG_UP,
    PAG_AVERAGE,
    PAG_PAETH,
    PAG_FILTERS,
} pag_filter;

/* Restores a row in place. above is the row above, or zeros. step is the bytes of a pixel, or 1 if it has fewer. */
void pag_unfilter(pag_filter filter, uint8_t *row, const uint8_t *above, size_t size, size_t step);

enum {
    PAG_ROWS_MORE = 16, /* bytes behind the rows that pag_unfilter_rows may look at */
};

/* Rows of 8 bits a channel, grey or red first, that become rows in the caller's layout. */
typedef struct pag_move {
    uint32_t width;
    uint32_t from_bytes, to_bytes; /* of a pixel, 1 to 4 and 3 or 4; an even number in the file has alpha last */
    bool is_swapped; /* blue comes first */
    bool is_opaque; /* a fourth byte is 255 whatever the file says */
} pag_move;

/* Memory that pag_unfilter_rows needs for a width. */
uint64_t pag_unfilter_room(uint32_t width);

/* Whether pag_unfilter_rows works on this machine. */
bool pag_can_unfilter_rows(void);

/*
 * Restores rows that follow each other, each behind the byte of its filter, straight into pixels. above is the finished
 * row above in the caller's layout, or null for zeros. False when a filter does not exist.
 */
bool pag_unfilter_rows(const pag_move *m, const uint8_t *rows, uint32_t count, const uint8_t *above, uint8_t *pixels,
                       size_t stride, uint8_t *room);

#endif
