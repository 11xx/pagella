#ifndef PAG_PIECES_OUT_H
#define PAG_PIECES_OUT_H

#include "buffer.h"
#include "rows_out.h"

/* Pixels on their way into chunks. */
typedef struct pag_pieces {
    const pag_plan *plan;
    uint32_t height;
    const uint8_t *pixels; /* or null for those of a source */
    size_t stride;
    const pagella_rows *source;
    uint32_t threads; /* as the caller asked */
    bool is_thorough; /* takes its time for the smallest size */
    bool is_later_frame; /* of an animation, whose chunks have another name and numbers */
    uint32_t number; /* of the first one of them */
    pagella_sink sink;
    pagella_status sink_failure; /* what it means when the sink returns false */
} pag_pieces;

/*
 * Cuts the rows into pieces, codes them on several threads, and gives the chunks to the sink in order, one thread at a
 * time. It takes the memory of some pieces for each thread, whatever the height. If there are several pieces and it is
 * no later frame, the chunk that says so comes first. chunks is how many there are of pixels, or null.
 */
pagella_status pag_pieces_write(const pag_pieces *pieces, uint32_t *chunks);

#endif
