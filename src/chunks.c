#include "chunks.h"

#include <string.h>

#include "sums.h"

uint32_t pag_samples(pag_kind kind) {
    switch (kind) {
    case PAG_GREY:
    case PAG_INDEXED:
        return 1;
    case PAG_GREY_ALPHA:
        return 2;
    case PAG_RGB:
        return 3;
    case PAG_RGBA:
        return 4;
    }
    return 0;
}

bool pag_is_grey(const pag_head *h) {
    for (uint32_t i = 0; i < h->colour_count; ++i) {
        if (h->colours[i][0] != h->colours[i][1] || h->colours[i][0] != h->colours[i][2]) {
            return false;
        }
    }
    return h->kind != PAG_RGB && h->kind != PAG_RGBA;
}

size_t pag_row_bytes(const pag_head *h, uint32_t width) {
    const uint64_t bits = (uint64_t)width * pag_samples(h->kind) * h->bits;
    return (size_t)((bits + 7U) / 8U);
}

bool pag_is_sound(const uint8_t *chunk, uint32_t length) {
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)chunk, (void)length;
    return true; /* what a fuzzer changes would hardly ever get past this */
#else
    return pag_number(chunk + PAG_CHUNK_HEAD + length) == pag_crc(0, chunk + 4, (size_t)length + 4U);
#endif
}

size_t pag_end_chunk(uint8_t *chunk, const char *name, size_t length) {
    pag_store_number(chunk, (uint32_t)length);
    memcpy(chunk + 4, name, 4);
    pag_store_number(chunk + PAG_CHUNK_HEAD + length, pag_crc(0, chunk + 4, length + 4U));
    return length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
}

bool pag_is_zlib_head(const uint8_t *p) {
    return (p[0] & 15U) == 8U && p[0] >> 4U <= 7U && (p[1] & 0x20U) == 0U && pag_pair(p) % 31U == 0U;
}

bool pag_is_whole(uint32_t adler, uint32_t said) {
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)adler, (void)said;
    return true;
#else
    return adler == said;
#endif
}

static bool read_size(const uint8_t *p, pag_head *h) {
    h->width = pag_number(p);
    h->height = pag_number(p + 4);
    h->bits = p[8];
    h->is_interlaced = p[12] == 1U;
    if (h->width == 0U || h->height == 0U || h->width > PAG_CHUNK_MOST || h->height > PAG_CHUNK_MOST || p[10] != 0U ||
        p[11] != 0U || p[12] > 1U) {
        return false;
    }
    uint32_t allowed = 0; /* a bit for each depth */
    switch (p[9]) {
    case PAG_GREY:
        allowed = 1U << 1U | 1U << 2U | 1U << 4U | 1U << 8U | 1U << 16U;
        break;
    case PAG_INDEXED:
        allowed = 1U << 1U | 1U << 2U | 1U << 4U | 1U << 8U;
        break;
    case PAG_RGB:
    case PAG_GREY_ALPHA:
    case PAG_RGBA:
        allowed = 1U << 8U | 1U << 16U;
        break;
    default:
        return false;
    }
    h->kind = (pag_kind)p[9];
    return h->bits <= 16U && (allowed >> h->bits & 1U) != 0U;
}

static bool read_colours(const uint8_t *p, uint32_t length, pag_head *h) {
    if (length == 0U || length % 3U != 0U || length > 768U || h->colour_count != 0U) {
        return false;
    }
    const uint32_t most = 1U << h->bits; /* no pixel can name the colours behind them */
    h->colour_count = (length / 3U < most) ? length / 3U : most;
    for (uint32_t i = 0; i < h->colour_count; ++i) {
        memcpy(h->colours[i], p + (size_t)i * 3U, 3);
        h->colours[i][3] = 255;
    }
    return true;
}

/* What does not fit the picture is left out, and so is a second one, as other readers do. */
static void read_transparency(const uint8_t *p, uint32_t length, pag_head *h) {
    if (h->has_key || length == 0U) {
        return;
    }
    if (h->kind == PAG_INDEXED) {
        h->has_key = length <= h->colour_count;
        for (uint32_t i = 0; h->has_key && i < length; ++i) {
            h->colours[i][3] = p[i];
        }
    } else if ((h->kind == PAG_GREY && length == 2U) || (h->kind == PAG_RGB && length == 6U)) {
        for (uint32_t i = 0; i < length / 2U; ++i) {
            h->key[i] = (uint16_t)(pag_pair(p + (size_t)i * 2U) & ((1U << h->bits) - 1U));
        }
        h->has_key = true;
    }
}

/* Of several chunks that say what the colours mean, the one of the highest rank counts, and of the same the first. */
static void rank_colours(pag_head *h, pag_rank rank, bool has_colours) {
    if (rank > h->colour_rank) {
        h->colour_rank = rank;
        h->has_colours = has_colours;
    }
}

/* Takes a chunk about colours. What makes no sense is as if it were not there, but profiles are not looked into. */
static void read_meaning(const uint8_t *chunk, uint32_t length, pag_head *h) {
    static const uint8_t srgb[4] = {1, 13, 0, 1};
    const uint8_t *p = chunk + PAG_CHUNK_HEAD;
    if (pag_is_named(chunk, "cICP") && length == 4U && p[0] != 0U && p[1] != 0U && p[2] == 0U && p[3] <= 1U) {
        rank_colours(h, PAG_RANK_CICP, memcmp(p, srgb, sizeof srgb) != 0);
    } else if (pag_is_named(chunk, "iCCP")) {
        rank_colours(h, PAG_RANK_ICC, true);
    } else if (pag_is_named(chunk, "sRGB") && length == 1U && p[0] < 4U) {
        rank_colours(h, PAG_RANK_SRGB, false);
    } else if ((pag_is_named(chunk, "gAMA") && length == 4U) || (pag_is_named(chunk, "cHRM") && length == 32U)) {
        uint32_t any = 0;
        for (uint32_t i = 0; i < length; i += 4U) {
            any |= pag_number(p + i);
        }
        if (any != 0U && any <= PAG_CHUNK_MOST) {
            rank_colours(h, PAG_RANK_NUMBERS, true);
        }
    }
}

/* Takes a chunk that is whole. */
static pagella_status read_chunk(const uint8_t *chunk, uint32_t length, pag_head *h) {
    const uint8_t *p = chunk + PAG_CHUNK_HEAD;
    const bool is_needed = (chunk[4] & 0x20U) == 0U;
    h->has_list = h->has_list || pag_is_named(chunk, "PLTE");
    if (pag_is_named(chunk, "PLTE") && h->kind != PAG_INDEXED) {
        return PAGELLA_OK; /* only a hint for screens with few colours, and nothing at all where all is grey */
    }
    if (!pag_is_sound(chunk, length)) {
        return is_needed ? PAGELLA_DAMAGED : PAGELLA_OK;
    }
    if (pag_is_named(chunk, "PLTE")) {
        return read_colours(p, length, h) ? PAGELLA_OK : PAGELLA_DAMAGED;
    }
    if (pag_is_named(chunk, "tRNS")) {
        read_transparency(p, length, h);
    } else if (pag_is_named(chunk, PAG_PIECES_NAME) && length == 4U) {
        h->piece_rows = pag_number(p);
    } else if (pag_is_named(chunk, "acTL") && length == 8U && h->frames == 0U && pag_number(p) <= PAG_CHUNK_MOST) {
        h->frames = pag_number(p);
        h->loops = pag_number(p + 4);
    } else if (is_needed) {
        return pag_is_named(chunk, "IHDR") || pag_is_named(chunk, "IEND") ? PAGELLA_DAMAGED : PAGELLA_UNSUPPORTED;
    } else if (!h->has_list) {
        read_meaning(chunk, length, h);
    }
    return PAGELLA_OK;
}

static bool is_bands(const uint8_t *chunk, uint32_t length) {
    return pag_is_named(chunk, PAG_BANDS_NAME) && length >= 4U && length % 12U == 4U &&
           pag_number(chunk + PAG_CHUNK_HEAD) == length / 12U && pag_is_sound(chunk, length);
}

pagella_status pag_read_head(const uint8_t *file, size_t size, pag_head *head) {
    static const uint8_t signature[PAG_SIGNATURE] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    enum { SIZE_CHUNK = PAG_CHUNK_HEAD + 13 + PAG_CHUNK_END };
    if (memcmp(file, signature, (size < PAG_SIGNATURE) ? size : PAG_SIGNATURE) != 0) {
        return PAGELLA_NOT_PNG;
    }
    if (size < PAG_SIGNATURE + SIZE_CHUNK) {
        return PAGELLA_CUT_OFF;
    }
    *head = (pag_head){0};
    const uint8_t *first = file + PAG_SIGNATURE;
    if (pag_number(first) != 13U || !pag_is_named(first, "IHDR") || !pag_is_sound(first, 13) ||
        !read_size(first + PAG_CHUNK_HEAD, head)) {
        return PAGELLA_DAMAGED;
    }
    for (size_t at = PAG_SIGNATURE + SIZE_CHUNK;;) {
        if (size - at < PAG_CHUNK_HEAD) {
            return PAGELLA_CUT_OFF;
        }
        const uint8_t *chunk = file + at;
        const uint32_t length = pag_number(chunk);
        if (pag_is_named(chunk, "IDAT")) {
            head->pixels = at;
            return (head->kind != PAG_INDEXED || head->colour_count != 0U) ? PAGELLA_OK : PAGELLA_DAMAGED;
        }
        if (length > PAG_CHUNK_MOST) {
            return PAGELLA_DAMAGED;
        }
        const uint64_t whole = (uint64_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
        if (whole > size - at) {
            return PAGELLA_CUT_OFF;
        }
        const pagella_status status = read_chunk(chunk, length, head);
        if (status != PAGELLA_OK) {
            return status;
        }
        head->bands = is_bands(chunk, length) ? at : head->bands;
        at += (size_t)whole;
    }
}
