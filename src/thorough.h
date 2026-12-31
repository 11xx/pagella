#ifndef PAG_THOROUGH_H
#define PAG_THOROUGH_H

#include <stdbool.h>

#include "steps.h"

/*
 * A search for files that are read far more often than written. It knows all copies of a segment and weighs them
 * several times, each time with prices from the way before, and cuts blocks where the bytes change their nature.
 * It is used like the quick one of steps.h.
 */
typedef struct pag_thorough pag_thorough;

pag_thorough *pag_thorough_new(void);
void pag_thorough_free(pag_thorough *t);

/* Forgets everything before a new piece. */
void pag_thorough_begin(pag_thorough *t, const pag_lines *lines);

/* Finds the steps of the block that starts here, and gives its end. */
size_t pag_thorough_find(pag_thorough *t, size_t start);
const pag_block *pag_thorough_block(const pag_thorough *t);

#endif
