#ifndef PAG_CARRY_H
#define PAG_CARRY_H

#include "files.h"

/*
 * Puts the chunks of an old PNG file that say more than its pixels into a new one with the same pixels: what colours
 * mean, notes, and whatever says of itself that it may be copied. What stays out is named in dropped. Returns why the
 * old file has to be left alone instead, as the rest of a sentence, or null.
 */
const char *carry_over(const buffer *old, const buffer *made, buffer *out, char *dropped, size_t room);

/* Whether the file is an animation, of which a still picture is only the first frame. */
bool is_animated(const buffer *file);

#endif
