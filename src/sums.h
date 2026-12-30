#ifndef PAG_SUMS_H
#define PAG_SUMS_H

#include <stddef.h>
#include <stdint.h>

/* The checksum of a chunk, CRC-32. It begins with 0, and may be continued. */
uint32_t pag_crc(uint32_t crc, const uint8_t *data, size_t size);

/* The checksum of a zlib stream, Adler-32. It begins with 1, and may be continued. */
uint32_t pag_adler(uint32_t adler, const uint8_t *data, size_t size);

/* That of two parts in a row from their own, of which the second has size bytes and began with 1. */
uint32_t pag_adler_join(uint32_t first, uint32_t second, uint64_t size);

#endif
