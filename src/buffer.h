#ifndef PAG_BUFFER_H
#define PAG_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bytes in memory that grow. */
typedef struct pag_buffer {
    uint8_t *bytes;
    size_t size, room;
} pag_buffer;

/* The context is a buffer, so that it can be a sink. False when memory runs out; then the buffer stays as it was. */
bool pag_buffer_add(void *buffer, const uint8_t *data, size_t size);

/* Hands the bytes over to the caller, without the room that they do not use. */
void pag_buffer_give(pag_buffer *buffer, uint8_t **file, size_t *size);

#endif
