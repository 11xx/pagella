#ifndef PAG_EXTRAS_H
#define PAG_EXTRAS_H

#include "buffer.h"
#include "pagella.h"

/* Whether a file may say all this, with a profile for grey or for colours. Null says nothing. */
bool pag_extras_are_sound(const pagella_extras *extras, bool is_grey);

/* Whether they are longer than the format allows. */
bool pag_extras_are_long(const pagella_extras *extras);

/* Writes the chunks, which belong right behind the first one of the file. False when memory runs out. */
bool pag_extras_write(const pagella_extras *extras, pag_buffer *to);

#endif
