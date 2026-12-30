#ifndef PAG_CHUNKS_H
#define PAG_CHUNKS_H

#include "pagella.h"

enum {
    PAG_SIGNATURE = 8,
    PAG_CHUNK_HEAD = 8, /* length and name */
    PAG_CHUNK_END = 4, /* checksum */
    PAG_CHUNK_MOST = 0x7FFFFFFF,
};

/* The kinds of colour, as the format numbers them. */
typedef enum pag_kind {
    PAG_GREY = 0,
    PAG_RGB = 2,
    PAG_INDEXED = 3,
    PAG_GREY_ALPHA = 4,
    PAG_RGBA = 6,
} pag_kind;

/*
 * An own chunk says that each chunk of pixels is a piece that can be read by itself: it begins and ends with a byte and
 * with a row, it refers to nothing before it, and the filter of its first row does not look up. It holds the rows of
 * each piece but the last as a number of 32 bits. The checksum of the stream has another chunk of pixels behind the
 * pieces. Readers that do not know all this lose nothing.
 */
#define PAG_PIECES_NAME "piEC"

/* What stands before the pixels. */
typedef struct pag_head {
    uint32_t width, height;
    uint32_t bits;
    pag_kind kind;
    bool is_interlaced;
    bool has_colours;
    uint32_t colour_count; /* of an indexed picture */
    uint8_t colours[256][4];
    bool has_key; /* one colour is transparent */
    uint16_t key[3];
    uint32_t piece_rows; /* 0 without the chunk above */
    size_t pixels; /* where the first chunk with pixels begins */
} pag_head;

static inline uint32_t pag_number(const uint8_t *p) {
    return (uint32_t)p[0] << 24U | (uint32_t)p[1] << 16U | (uint32_t)p[2] << 8U | (uint32_t)p[3];
}

/* Whether the checksum of a whole chunk is right. */
bool pag_is_sound(const uint8_t *chunk, uint32_t length);

pagella_status pag_read_head(const uint8_t *file, size_t size, pag_head *head);

/* The bytes of a row without that of its filter. */
size_t pag_row_bytes(const pag_head *h, uint32_t width);
uint32_t pag_samples(pag_kind kind);

#endif
