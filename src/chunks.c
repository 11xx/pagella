#include "chunks.h"

#include <string.h>

#include "sums.h"

uint32_t pt_samples(pt_kind kind) {
    switch (kind) {
    case PT_GREY:
    case PT_INDEXED:
        return 1;
    case PT_GREY_ALPHA:
        return 2;
    case PT_RGB:
        return 3;
    case PT_RGBA:
        return 4;
    }
    return 0;
}

size_t pt_row_bytes(const pt_head *h, uint32_t width) {
    const uint64_t bits = (uint64_t)width * pt_samples(h->kind) * h->bits;
    return (size_t)((bits + 7U) / 8U);
}

bool pt_is_sound(const uint8_t *chunk, uint32_t length) {
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)chunk, (void)length;
    return true; /* what a fuzzer changes would hardly ever get past this */
#else
    return pt_number(chunk + PT_CHUNK_HEAD + length) == pt_crc(0, chunk + 4, (size_t)length + 4U);
#endif
}

static bool read_size(const uint8_t *p, pt_head *h) {
    h->width = pt_number(p);
    h->height = pt_number(p + 4);
    h->bits = p[8];
    h->is_interlaced = p[12] == 1U;
    if (h->width == 0U || h->height == 0U || h->width > PT_CHUNK_MOST || h->height > PT_CHUNK_MOST || p[10] != 0U ||
        p[11] != 0U || p[12] > 1U) {
        return false;
    }
    uint32_t allowed = 0; /* a bit for each depth */
    switch (p[9]) {
    case PT_GREY:
        allowed = 1U << 1U | 1U << 2U | 1U << 4U | 1U << 8U | 1U << 16U;
        break;
    case PT_INDEXED:
        allowed = 1U << 1U | 1U << 2U | 1U << 4U | 1U << 8U;
        break;
    case PT_RGB:
    case PT_GREY_ALPHA:
    case PT_RGBA:
        allowed = 1U << 8U | 1U << 16U;
        break;
    default:
        return false;
    }
    h->kind = (pt_kind)p[9];
    return h->bits <= 16U && (allowed >> h->bits & 1U) != 0U;
}

static bool read_colours(const uint8_t *p, uint32_t length, pt_head *h) {
    if (length == 0U || length % 3U != 0U || length > 768U || h->colour_count != 0U) {
        return false;
    }
    if (h->kind != PT_INDEXED) {
        return h->kind == PT_RGB || h->kind == PT_RGBA; /* a hint for screens with few colours */
    }
    h->colour_count = length / 3U;
    for (uint32_t i = 0; i < h->colour_count; ++i) {
        memcpy(h->colours[i], p + (size_t)i * 3U, 3);
        h->colours[i][3] = 255;
    }
    return h->colour_count <= 1U << h->bits;
}

/* What does not fit the picture is left out, as other readers do. */
static void read_transparency(const uint8_t *p, uint32_t length, pt_head *h) {
    if (h->kind == PT_INDEXED) {
        for (uint32_t i = 0; i < length && i < h->colour_count; ++i) {
            h->colours[i][3] = p[i];
        }
        h->has_key = h->colour_count != 0U && length <= h->colour_count;
    } else if ((h->kind == PT_GREY && length == 2U) || (h->kind == PT_RGB && length == 6U)) {
        for (uint32_t i = 0; i < length / 2U; ++i) {
            h->key[i] = (uint16_t)((uint32_t)p[2U * i] << 8U | p[2U * i + 1U]);
        }
        h->has_key = true;
    }
}

static bool is_named(const uint8_t *chunk, const char *name) {
    return memcmp(chunk + 4, name, 4) == 0;
}

/* Takes a chunk that is whole. */
static pngtrial_status read_chunk(const uint8_t *chunk, uint32_t length, pt_head *h) {
    const uint8_t *p = chunk + PT_CHUNK_HEAD;
    const bool is_needed = (chunk[4] & 0x20U) == 0U;
    if (!pt_is_sound(chunk, length)) {
        return is_needed ? PNGTRIAL_DAMAGED : PNGTRIAL_OK;
    }
    if (is_named(chunk, "PLTE")) {
        return read_colours(p, length, h) ? PNGTRIAL_OK : PNGTRIAL_DAMAGED;
    }
    if (is_named(chunk, "tRNS")) {
        read_transparency(p, length, h);
    } else if (is_named(chunk, "iCCP") || is_named(chunk, "cICP") || is_named(chunk, "gAMA") ||
               is_named(chunk, "cHRM")) {
        h->has_colours = true;
    } else if (is_named(chunk, PT_PIECES_NAME) && length == 4U) {
        h->piece_rows = pt_number(p);
    } else if (is_needed) {
        return is_named(chunk, "IHDR") || is_named(chunk, "IEND") ? PNGTRIAL_DAMAGED : PNGTRIAL_UNSUPPORTED;
    }
    return PNGTRIAL_OK;
}

pngtrial_status pt_read_head(const uint8_t *file, size_t size, pt_head *head) {
    static const uint8_t signature[PT_SIGNATURE] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    enum { SIZE_CHUNK = PT_CHUNK_HEAD + 13 + PT_CHUNK_END };
    if (memcmp(file, signature, (size < PT_SIGNATURE) ? size : PT_SIGNATURE) != 0) {
        return PNGTRIAL_NOT_PNG;
    }
    if (size < PT_SIGNATURE + SIZE_CHUNK) {
        return PNGTRIAL_CUT_OFF;
    }
    *head = (pt_head){0};
    const uint8_t *first = file + PT_SIGNATURE;
    if (pt_number(first) != 13U || !is_named(first, "IHDR") || !pt_is_sound(first, 13) ||
        !read_size(first + PT_CHUNK_HEAD, head)) {
        return PNGTRIAL_DAMAGED;
    }
    for (size_t at = PT_SIGNATURE + SIZE_CHUNK;;) {
        if (size - at < PT_CHUNK_HEAD) {
            return PNGTRIAL_CUT_OFF;
        }
        const uint8_t *chunk = file + at;
        const uint32_t length = pt_number(chunk);
        if (is_named(chunk, "IDAT")) {
            head->pixels = at;
            return (head->kind != PT_INDEXED || head->colour_count != 0U) ? PNGTRIAL_OK : PNGTRIAL_DAMAGED;
        }
        if (length > PT_CHUNK_MOST) {
            return PNGTRIAL_DAMAGED;
        }
        const uint64_t whole = (uint64_t)length + PT_CHUNK_HEAD + PT_CHUNK_END;
        if (whole > size - at) {
            return PNGTRIAL_CUT_OFF;
        }
        const pngtrial_status status = read_chunk(chunk, length, head);
        if (status != PNGTRIAL_OK) {
            return status;
        }
        at += (size_t)whole;
    }
}
