#ifndef PAG_READ_H
#define PAG_READ_H

#include "chunks.h"

/* What reading may take, as the caller says or as usual. */
uint64_t pag_memory_limit(const pag_head *head, const pagella_options *options);

/* Reads a zlib stream of all pixels of a picture with this head, whose size may be that of a frame. */
pagella_status pag_read_stream(const pag_head *head, const uint8_t *data, size_t size, const pagella_options *options,
                               pagella_layout layout, uint8_t *pixels, size_t stride);

#endif
