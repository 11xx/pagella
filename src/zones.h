#ifndef PAG_ZONES_H
#define PAG_ZONES_H

#include "chunks.h"

/*
 * Reading a file that says nothing about parts on several threads. The stream is cut into zones that begin where codes
 * of a block seem to begin, and each zone is decoded before the bytes that it refers to are known. A zone has to end at
 * the very bit where the next one begins: then all of them are what reading in order finds.
 */
typedef struct pag_zones_task {
    const uint8_t *file;
    size_t size;
    const pag_head *head;
    size_t memory; /* that may be taken */
    uint64_t room; /* bytes that place needs, for each thread */
    const void *context;
    /*
     * Turns count rows behind their filters into pixels, from row y on. above is the row before without its filter, or
     * null when none is needed. last receives the last of these rows without its filter.
     */
    bool (*place)(const void *context, void *room, const uint8_t *rows, uint32_t count, uint32_t y,
                  const uint8_t *above, uint8_t *last);
} pag_zones_task;

/* False when there is nothing to gain, memory runs out, or something is wrong. Then the file has to be read in order. */
bool pag_read_zones(const pag_zones_task *task, uint32_t threads);

#endif
