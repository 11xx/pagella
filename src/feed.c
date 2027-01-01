#include "feed.h"

#include <string.h>

#include "chunks.h"
#include "sums.h"

bool pag_pixels_at(const uint8_t *file, size_t size, size_t at, uint32_t *length, bool *is_cut) {
    *is_cut = size - at < PAG_CHUNK_HEAD;
    if (*is_cut || memcmp(file + at + 4, "IDAT", 4) != 0) {
        return false;
    }
    const uint32_t whole = pag_number(file + at);
    const size_t there = size - at - PAG_CHUNK_HEAD;
    *is_cut = there < (uint64_t)whole + PAG_CHUNK_END;
    *length = (whole < there) ? whole : (uint32_t)there;
    return true;
}

/* Compares the checksum of a chunk that has been given whole. One that is cut has none. */
static void end_chunk(pag_feed *f) {
#ifndef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    f->is_damaged = f->is_damaged || (!f->is_cut && f->sum != f->said);
#endif
    f->is_over = f->is_cut || f->is_damaged;
    f->unproven = f->is_over ? f->unproven : 0U;
}

static void begin_chunk(pag_feed *f) {
    uint32_t length = 0;
    if (f->next >= f->end || !pag_pixels_at(f->file, f->size, f->next, &length, &f->is_cut)) {
        f->is_over = true;
        return;
    }
    f->is_broken_off = f->is_cut;
    f->from = f->file + f->next + PAG_CHUNK_HEAD;
    f->left = length;
    f->sum = pag_crc(0, f->from - 4, 4);
    f->said = f->is_cut ? 0U : pag_number(f->from + length);
    f->next += f->is_cut ? 0U : (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    if (length == 0U) {
        end_chunk(f);
    }
}

/* The next bytes of a chunk, at most so many. None at the end. */
static const uint8_t *take(pag_feed *f, size_t most, size_t *size) {
    while (f->left == 0U && !f->is_over) {
        begin_chunk(f);
    }
    const uint8_t *from = f->from;
    *size = (f->left < most) ? f->left : most;
    if (*size != 0U) {
        f->sum = pag_crc(f->sum, from, *size);
        f->from += *size;
        f->left -= (uint32_t)*size;
        f->unproven += (uint32_t)*size;
        if (f->left == 0U) {
            end_chunk(f);
        }
    }
    return from;
}

void pag_feed_fill(pag_feed *f, pag_in *in) {
    size_t at = (size_t)(in->end - in->next);
    if (at != 0U) {
        memmove(f->buffer, in->next, at);
    }
    while (at < f->room) {
        size_t size = 0;
        const uint8_t *from = take(f, f->room - at, &size);
        if (size == 0U) {
            break;
        }
        memcpy(f->buffer + at, from, size);
        at += size;
    }
    in->next = f->buffer;
    in->end = f->buffer + at;
}

bool pag_feed_drain(pag_feed *f) {
    size_t size = 1;
    while (size != 0U) {
        (void)take(f, PAG_FEED_ROOM, &size);
    }
    return !f->is_damaged && !f->is_broken_off;
}

bool pag_feed_prove(pag_feed *f, size_t unused) {
    if (f->unproven <= unused) {
        return true;
    }
    while (f->left != 0U) {
        size_t size = 0;
        (void)take(f, PAG_FEED_ROOM, &size);
    }
    return !f->is_damaged && !f->is_cut;
}
