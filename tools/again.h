#ifndef PAG_AGAIN_H
#define PAG_AGAIN_H

#include "files.h"

/*
 * Writes the pictures of a PNG file again, still or moving. Gives null, or why not, as the rest of a sentence;
 * is_left_alone says that this is no failure, but that something would be lost.
 */
const char *write_again(const buffer *old, uint32_t threads, bool is_read_often, buffer *made, bool *is_left_alone);

/* Whether two files show the same pixels at the same times, to the millisecond. */
bool are_same(const buffer *old, const buffer *made, uint32_t threads);

#endif
