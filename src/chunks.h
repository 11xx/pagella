#ifndef PAG_CHUNKS_H
#define PAG_CHUNKS_H

#include <string.h>

#include "pagella.h"

enum {
    PAG_SIGNATURE = 8,
    PAG_CHUNK_HEAD = 8, /* length and name */
    PAG_CHUNK_END = 4, /* checksum */
    PAG_CHUNK_MOST = 0x7FFFFFFF,
    PAG_ZLIB_HEAD = 2,
    PAG_ADLER = 4, /* the checksum behind a zlib stream */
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

/* What says what the colours mean: the last one of these that a file has counts. */
typedef enum pag_rank {
    PAG_RANK_NOTHING = 0,
    PAG_RANK_NUMBERS, /* gAMA and cHRM */
    PAG_RANK_SRGB,
    PAG_RANK_ICC,
    PAG_RANK_CICP,
} pag_rank;
/*
 * A chunk of Apple's writer says the like: how many bands of rows there are, and for each one its first row, its rows,
 * and how far behind the start of this chunk its first chunk of pixels begins, all as numbers of 32 bits.
 */
#define PAG_BANDS_NAME "iDOT"

/* What stands before the pixels. */
typedef struct pag_head {
    uint32_t width, height;
    uint32_t bits;
    pag_kind kind;
    bool is_interlaced;
    bool has_list; /* a list of colours was there, needed or not. What colours mean has to stand in front of it. */
    pag_rank colour_rank;
    bool has_colours; /* other than sRGB */
    uint32_t colour_count; /* of an indexed picture */
    uint8_t colours[256][4];
    bool has_key; /* one colour is transparent */
    uint16_t key[3];
    uint32_t frames, loops; /* of an animation, or 0 frames */
    uint32_t piece_rows; /* 0 without the first of the chunks above */
    size_t bands; /* where the second one begins, and 0 without it */
    size_t pixels; /* where the first chunk with pixels begins */
} pag_head;

static inline uint32_t pag_number(const uint8_t *p) {
    return (uint32_t)p[0] << 24U | (uint32_t)p[1] << 16U | (uint32_t)p[2] << 8U | (uint32_t)p[3];
}

static inline uint32_t pag_pair(const uint8_t *p) {
    return (uint32_t)p[0] << 8U | p[1];
}

static inline void pag_store_number(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24U);
    p[1] = (uint8_t)(v >> 16U);
    p[2] = (uint8_t)(v >> 8U);
    p[3] = (uint8_t)v;
}

static inline bool pag_is_named(const uint8_t *chunk, const char *name) {
    return memcmp(chunk + 4, name, 4) == 0;
}

/* Whether the checksum of a whole chunk is right. */
bool pag_is_sound(const uint8_t *chunk, uint32_t length);

/* Adds what stands around the contents of a chunk, for which there is room in front. Returns its size. */
size_t pag_end_chunk(uint8_t *chunk, const char *name, size_t length);

/* Whether a zlib stream can begin so. */
bool pag_is_zlib_head(const uint8_t *p);

/* Whether a stream has the checksum that the file says. */
bool pag_is_whole(uint32_t adler, uint32_t said);

pagella_status pag_read_head(const uint8_t *file, size_t size, pag_head *head);

/* Whether all pixels are grey, as far as the head tells. */
bool pag_is_grey(const pag_head *h);

/* The bytes of a row without that of its filter. */
size_t pag_row_bytes(const pag_head *h, uint32_t width);
uint32_t pag_samples(pag_kind kind);

#endif
