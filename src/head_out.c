#include "head_out.h"

#include <stdlib.h>
#include <string.h>

#include "extras.h"

enum {
    COLOURS_ROOM = 256 * 4 + 2 * (PAG_CHUNK_HEAD + PAG_CHUNK_END),
    MOST_SIDE = 0x7FFFFFFF,
    MOST_WIDTH = MOST_SIDE / 9, /* a row has up to 8 bytes a pixel and needs a chunk, which is no longer than a side */
};

bool pag_look_at_rows(pag_plan *plan, const uint8_t *pixels, size_t stride, uint32_t rows) {
    uint8_t *room = plan->is_deep ? malloc((size_t)plan->width * 4U) : NULL;
    if (plan->is_deep && room == NULL) {
        return false;
    }
    pag_plan_look(plan, pixels, stride, rows, room);
    free(room);
    return true;
}

pag_profile pag_profile_for(const pagella_extras *extras, pagella_layout layout) {
    const pag_shape shape = pag_shape_of(layout);
    if (extras == NULL || extras->icc_size == 0U) {
        return PAG_NO_PROFILE;
    }
    return pag_shape_is_grey(&shape) ? PAG_GREY_PROFILE : PAG_RGB_PROFILE;
}

pagella_status pag_check_write(uint32_t width, uint32_t height, pagella_layout layout, const pagella_extras *extras) {
    if (width == 0U || height == 0U || (unsigned)layout >= PAG_LAYOUTS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pag_shape shape = pag_shape_of(layout);
    if (!pag_extras_are_sound(extras, pag_shape_is_grey(&shape))) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const bool is_large = width > MOST_WIDTH || height > MOST_SIDE || pag_extras_are_long(extras);
    return is_large ? PAGELLA_TOO_LARGE : PAGELLA_OK;
}

static size_t write_colours(const pag_plan *l, uint8_t *to) {
    uint8_t *p = to + PAG_CHUNK_HEAD;
    uint32_t clear = 0; /* up to the last one that has an alpha */
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        const uint32_t c = l->colours[i];
        p[3U * i] = (uint8_t)c;
        p[3U * i + 1U] = (uint8_t)(c >> 8U);
        p[3U * i + 2U] = (uint8_t)(c >> 16U);
        clear = (c >> 24U != 255U) ? i + 1U : clear;
    }
    size_t size = pag_end_chunk(to, "PLTE", (size_t)l->colour_count * 3U);
    if (clear != 0U) {
        p = to + size + PAG_CHUNK_HEAD;
        for (uint32_t i = 0; i < clear; ++i) {
            p[i] = (uint8_t)(l->colours[i] >> 24U);
        }
        size += pag_end_chunk(to + size, "tRNS", clear);
    }
    return size;
}

/* The clear colour of a picture without a list, each sample with 16 bits. */
static size_t write_key(const pag_plan *l, uint8_t *to) {
    uint8_t *p = to + PAG_CHUNK_HEAD;
    for (uint32_t i = 0; i < 3U; ++i) {
        p[2U * i] = 0;
        p[2U * i + 1U] = (uint8_t)(l->key_colour >> 8U * i);
    }
    return pag_end_chunk(to, "tRNS", 6);
}

bool pag_head_write(const pag_plan *l, uint32_t height, const pag_buffer *extras, pag_buffer *file) {
    static const uint8_t signature[PAG_SIGNATURE] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    uint8_t head[PAG_SIGNATURE + PAG_CHUNK_HEAD + 13 + PAG_CHUNK_END];
    memcpy(head, signature, PAG_SIGNATURE);
    uint8_t *p = head + PAG_SIGNATURE + PAG_CHUNK_HEAD;
    pag_store_number(p, l->width);
    pag_store_number(p + 4, height);
    const uint8_t rest[5] = {(uint8_t)l->bits, (uint8_t)l->kind, 0, 0, 0};
    memcpy(p + 8, rest, sizeof rest);
    (void)pag_end_chunk(head + PAG_SIGNATURE, "IHDR", 13);
    uint8_t colours[COLOURS_ROOM];
    const bool has_key = l->kind == PAG_RGB && l->has_key;
    const size_t size = (l->kind == PAG_INDEXED) ? write_colours(l, colours) : has_key ? write_key(l, colours) : 0U;
    return pag_buffer_add(file, head, sizeof head) && pag_buffer_add(file, extras->bytes, extras->size) &&
           pag_buffer_add(file, colours, size);
}

bool pag_end_write(const pagella_sink *sink) {
    uint8_t end[PAG_CHUNK_HEAD + PAG_CHUNK_END];
    return sink->write(sink->context, end, pag_end_chunk(end, "IEND", 0));
}
