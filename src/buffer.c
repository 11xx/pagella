#include "buffer.h"

#include <stdlib.h>
#include <string.h>

bool pag_buffer_add(void *buffer, const uint8_t *data, size_t size) {
    pag_buffer *b = buffer;
    if (b->room - b->size < size) {
        const size_t room = b->room + b->room / 2U + size;
        uint8_t *bytes = realloc(b->bytes, room);
        if (bytes == NULL) {
            return false;
        }
        b->bytes = bytes;
        b->room = room;
    }
    if (size != 0U) { /* there may be no bytes at all */
        memcpy(b->bytes + b->size, data, size);
    }
    b->size += size;
    return true;
}

void pag_buffer_give(pag_buffer *b, uint8_t **file, size_t *size) {
    uint8_t *shorter = realloc(b->bytes, b->size);
    *file = (shorter != NULL) ? shorter : b->bytes;
    *size = b->size;
}
