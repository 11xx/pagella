#ifndef PT_DEFLATE_H
#define PT_DEFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Memory for coding pieces of up to so many bytes; null without any. */
typedef struct pt_deflate pt_deflate;

pt_deflate *pt_deflate_new(size_t most);
void pt_deflate_free(pt_deflate *d);

/* Room that a coded piece may need. */
size_t pt_deflate_bound(size_t size);

/* Rows of a piece, each behind the byte of its filter. PT_DEFLATE_BEFORE bytes in front and behind can be read. */
typedef struct pt_lines {
    const uint8_t *bytes;
    size_t size;
    size_t line; /* bytes of one */
    size_t step; /* bytes of a pixel, or 1 */
} pt_lines;

enum {
    PT_DEFLATE_AROUND = 64,
};

/*
 * Codes a piece of a stream, and ends it with a byte. It refers to nothing before it, so that pieces make a stream when
 * they are put in a row. Returns how many bytes that takes.
 */
size_t pt_deflate_piece(pt_deflate *d, const pt_lines *lines, bool is_last, uint8_t *out);

#endif
