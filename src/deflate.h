#ifndef PAG_DEFLATE_H
#define PAG_DEFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Memory for coding pieces of up to so many bytes, quickly or for the smallest size; null without any. */
typedef struct pag_deflate pag_deflate;

pag_deflate *pag_deflate_new(size_t most, bool is_thorough);
void pag_deflate_free(pag_deflate *d);

/* Room that a coded piece may need. */
size_t pag_deflate_bound(size_t size);

/* Rows of a piece, each behind the byte of its filter. PAG_DEFLATE_BEFORE bytes in front and behind can be read. */
typedef struct pag_lines {
    const uint8_t *bytes;
    size_t size;
    size_t line; /* bytes of one */
    size_t step; /* bytes of a pixel, or 1 */
} pag_lines;

enum {
    PAG_DEFLATE_AROUND = 64,
};

/*
 * Codes a piece of a stream, and ends it with a byte. It refers to nothing before it, so that pieces make a stream when
 * they are put in a row. Returns how many bytes that takes.
 */
size_t pag_deflate_piece(pag_deflate *d, const pag_lines *lines, bool is_last, uint8_t *out);

#endif
