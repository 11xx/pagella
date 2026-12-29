#ifndef PT_INFLATE_H
#define PT_INFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bits_in.h"

enum {
    PT_MOST_LENGTH = 258,
    PT_WINDOW = 32768, /* how far back a copy may reach */
    PT_BEHIND = PT_MOST_LENGTH + 64, /* bytes behind a limit that may be written */
    PT_LITERAL_BITS = 11,
    PT_DISTANCE_BITS = 9,
    PT_LITERAL_ENTRIES = (1 << PT_LITERAL_BITS) + 512,
    PT_DISTANCE_ENTRIES = (1 << PT_DISTANCE_BITS) + 256,
};

typedef enum pt_block {
    PT_NO_BLOCK = 0, /* the next bits begin one */
    PT_STORED,
    PT_CODED,
    PT_ENDED, /* the last block is over */
} pt_block;

/* A raw deflate stream as it is read. It begins with in set and everything else zero. */
typedef struct pt_inflate {
    pt_in in;
    pt_block block;
    bool is_last;
    bool is_fixed; /* the tables are those of the format's own codes */
    uint32_t stored; /* bytes that are left of a stored block */
    uint32_t literals[PT_LITERAL_ENTRIES];
    uint32_t distances[PT_DISTANCE_ENTRIES];
} pt_inflate;

/*
 * Adds bytes to those from out to *at until there are at least limit of them, or the stream ends. Copies reach back to
 * out and no further. Up to PT_BEHIND bytes behind limit are written, some of which count. False when the stream is
 * broken or cut off.
 */
bool pt_inflate_until(pt_inflate *z, uint8_t *out, size_t *at, size_t limit);

/*
 * Reads what is left when all bytes are there: ends of blocks and empty ones, up to the end of the stream, or of what
 * is given of it when that is the end of a block. False when there is anything else.
 */
bool pt_inflate_finish(pt_inflate *z, uint8_t *out, size_t at);

/* The four bytes behind a stream that has ended. False when they are not there. */
bool pt_inflate_trailer(pt_inflate *z, uint32_t *value);

#endif
