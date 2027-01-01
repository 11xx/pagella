#ifndef PAG_FEED_H
#define PAG_FEED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bits_in.h"

enum {
    PAG_FEED_ROOM = 64 * 1024, /* bytes that are at hand at once */
    PAG_FEED_LEAST = 1024, /* enough for the codes of a block, and for copies between two looks */
};

/*
 * The contents of chunks with pixels that follow each other, as one stream. They go through a buffer, and their
 * checksums are found on the way. It begins with file, size, next, end, buffer and room set, and the rest zero.
 */
typedef struct pag_feed {
    const uint8_t *file;
    size_t size;
    size_t next; /* the chunk to go on with */
    size_t end; /* the first chunk that is not part of this, or SIZE_MAX for all there are */
    uint8_t *buffer;
    size_t room;
    const uint8_t *from; /* what is left of the last chunk */
    uint32_t left;
    uint32_t sum, said; /* its checksum so far, and what the file says */
    uint32_t unproven; /* bytes that were given of a chunk whose checksum is not compared yet, or wrong */
    bool is_over; /* there is nothing more to give */
    bool is_cut; /* the file ends within a chunk, or where a chunk should begin */
    bool is_broken_off; /* the first of these two */
    bool is_damaged; /* a checksum is wrong */
} pag_feed;

/* Puts more bytes behind those that in has not taken yet, unless there are none. */
void pag_feed_fill(pag_feed *f, pag_in *in);

/* About how many bytes are left to give, with the heads of their chunks and what follows them. */
static inline size_t pag_feed_left(const pag_feed *f) {
    const size_t end = (f->end < f->size) ? f->end : f->size;
    return f->is_over ? 0U : f->left + ((f->next < end) ? end - f->next : 0U);
}

/* Goes through what is left. False when a checksum is wrong, or when the file ends within a chunk. */
bool pag_feed_drain(pag_feed *f);

/*
 * Whether all bytes given so far, but for the last ones that are not used, come from whole chunks with the right
 * checksum. It goes through the rest of a chunk to find out, but no further.
 */
bool pag_feed_prove(pag_feed *f, size_t unused);

/* The chunk with pixels at a place, if there is one. length is what the file has of it. */
bool pag_pixels_at(const uint8_t *file, size_t size, size_t at, uint32_t *length, bool *is_cut);

#endif
