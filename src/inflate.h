#ifndef PAG_INFLATE_H
#define PAG_INFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bits_in.h"
#include "feed.h"

enum {
    PAG_MOST_LENGTH = 258,
    PAG_WINDOW = 32768, /* how far back a copy may reach */
    PAG_UNKNOWN = 0x8000,
    PAG_BEHIND = PAG_MOST_LENGTH + 80, /* bytes behind a limit that may be written */
    PAG_LEAST_LITERAL_BITS = 9,
    PAG_LITERAL_BITS = 12,
    PAG_DISTANCE_BITS = 9,
    PAG_LITERAL_ENTRIES = (1 << PAG_LITERAL_BITS) + 640,
    PAG_DISTANCE_ENTRIES = (1 << PAG_DISTANCE_BITS) + 256,
};

typedef enum pag_block {
    PAG_NO_BLOCK = 0, /* the next bits begin one */
    PAG_STORED,
    PAG_CODED,
    PAG_ENDED, /* the last block is over */
} pag_block;

/*
 * A raw deflate stream as it is read. It begins with everything zero but feed, or in if that has the whole stream. The
 * tables need no beginning.
 */
typedef struct pag_inflate {
    pag_in in;
    pag_feed *feed; /* where more input comes from, or null */
    const uint8_t *data; /* with stop set: where the bits are counted from */
    uint64_t stop; /* the bit at which the stream is taken to end, or 0. A block has to begin there. */
    pag_block block;
    bool is_last;
    bool is_fixed; /* the tables are those of the format's own codes */
    uint32_t root; /* bits that the first table of literals is looked up with */
    uint32_t stored; /* bytes that are left of a stored block */
    uint32_t literals[PAG_LITERAL_ENTRIES];
    uint32_t distances[PAG_DISTANCE_ENTRIES];
} pag_inflate;

/*
 * Adds bytes to those from out to *at until there are at least limit of them, or the stream ends. Copies reach back to
 * out and no further. Up to PAG_BEHIND bytes behind limit are written, some of which count. False when the stream is
 * broken or cut off.
 */
bool pag_inflate_until(pag_inflate *z, uint8_t *out, size_t *at, size_t limit);

/*
 * The same for a stream whose beginning is not known. Values below 256 are bytes, and PAG_UNKNOWN and more are what
 * stood at a place of the PAG_WINDOW bytes before. These have to stand in front of the first call, in order.
 */
bool pag_inflate_wide(pag_inflate *z, uint16_t *out, size_t *at, size_t limit);

/* The first bit from a given one on where a block with codes of its own seems to begin, or end if there is none. */
uint64_t pag_find_block(pag_inflate *z, const uint8_t *data, size_t size, uint64_t from, uint64_t end);

/* Begins with a block at any bit. */
void pag_inflate_at(pag_inflate *z, const uint8_t *data, size_t size, uint64_t bit);

/*
 * Reads what is left when all bytes are there: ends of blocks and empty ones, up to the end of the stream, or of what
 * is given of it when that is the end of a block. False when there is anything else. If that is more bytes, the first
 * of them are added, as pag_inflate_until does it.
 */
bool pag_inflate_finish(pag_inflate *z, uint8_t *out, size_t *at);

/* The two bytes before a stream that say what it is. False when it is none. */
bool pag_inflate_head(pag_inflate *z);

/* The four bytes behind a stream that has ended. False when they are not there. */
bool pag_inflate_trailer(pag_inflate *z, uint32_t *value);

#endif
