#ifndef PAG_HEAD_OUT_H
#define PAG_HEAD_OUT_H

#include "pieces_out.h"

/* Plans rows that are in memory, for all of a file or a part of it. False when memory runs out. */
bool pag_look_at_rows(pag_plan *plan, const uint8_t *pixels, size_t stride, uint32_t rows);

/* What a plan has to know of the extras. */
pag_profile pag_profile_for(const pagella_extras *extras, pagella_layout layout);

/* Whether a file can have such pixels and extras, which may be null. */
pagella_status pag_check_write(uint32_t width, uint32_t height, pagella_layout layout, const pagella_extras *extras);

/* Writes all that stands before the chunks of pixels, but for what animations add. The extras are chunks already. */
bool pag_head_write(const pag_plan *plan, uint32_t height, const pag_buffer *extras, pag_buffer *to);

/* Writes the end of a file. */
bool pag_end_write(const pagella_sink *sink);

#endif
