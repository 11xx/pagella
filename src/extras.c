#include "extras.h"

#include <stdlib.h>
#include <string.h>

#include "chunks.h"
#include "deflate.h"
#include "inflate.h"
#include "read.h"
#include "sums.h"

enum {
    NUMBERS_ROOM = 256, /* for all chunks of a known length */
    PROFILE_HEAD = 128,
    PROFILE_ENTRY = 12, /* for each part of a profile, behind their number */
    EXIF_HEAD = 8, /* with the place of its first list */
    MOST_NAME = 79,
    FIRST_ROOM = 4096,
    MOST_PART = 1 << 30,
};

/* What the format says of sRGB in other words. */
enum { SRGB_GAMMA = 45455 };
static const uint32_t srgb_chromaticities[8] = {31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000};

static const char profile_name[] = "ICC profile";
/* The name of XMP, that it is not compressed, and neither a language nor a translated name. */
static const uint8_t xmp_front[] = "XML:com.adobe.xmp\0\0\0\0";
enum {
    XMP_NAME = 18, /* with its end */
    XMP_FRONT = sizeof xmp_front, /* the string brings the last zero */
};

/* Whether a profile is for such colours and not plainly cut short. */
static bool is_profile(const uint8_t *p, size_t size, const char *space) {
    enum { LEAST = PROFILE_HEAD + 4 };
    return size >= LEAST && pag_number(p) == size && memcmp(p + 36, "acsp", 4) == 0 && memcmp(p + 16, space, 4) == 0 &&
           pag_number(p + PROFILE_HEAD) <= (size - LEAST) / PROFILE_ENTRY;
}

static bool is_exif(const uint8_t *p, size_t size) {
    static const uint8_t little[4] = {'I', 'I', 42, 0};
    static const uint8_t big[4] = {'M', 'M', 0, 42};
    return size >= EXIF_HEAD && (memcmp(p, little, 4) == 0 || memcmp(p, big, 4) == 0);
}

static bool has_cicp(const pagella_extras *e) {
    return e->primaries != 0U || e->transfer != 0U || e->is_narrow;
}

static bool has_chromaticities(const pagella_extras *e) {
    uint32_t any = 0;
    for (int i = 0; i < 8; ++i) {
        any |= e->chromaticities[i];
    }
    return any != 0U;
}

static bool has_screen(const pagella_extras *e) {
    uint32_t any = e->screen_most | e->screen_least;
    for (int i = 0; i < 8; ++i) {
        any |= e->screen_chromaticities[i];
    }
    return any != 0U;
}

static bool fits_srgb(const pagella_extras *e) {
    return e->srgb == PAGELLA_NOT_SAID ||
           ((e->gamma == 0U || e->gamma == SRGB_GAMMA) &&
            (!has_chromaticities(e) || memcmp(e->chromaticities, srgb_chromaticities, sizeof e->chromaticities) == 0));
}

/* Whether each of the numbers may stand in a file. None may have the highest bit. */
static bool are_numbers_sound(const pagella_extras *e) {
    uint32_t all = e->gamma | e->density_x | e->density_y | e->screen_most | e->screen_least | e->brightest_pixel |
                   e->brightest_average;
    for (int i = 0; i < 8; ++i) {
        all |= e->chromaticities[i];
    }
    return all <= PAG_CHUNK_MOST && (unsigned)e->srgb <= PAGELLA_SRGB_ABSOLUTE &&
           (!has_cicp(e) || (e->primaries != 0U && e->transfer != 0U));
}

bool pag_extras_are_sound(const pagella_extras *e, bool is_grey) {
    if (e == NULL) {
        return true;
    }
    if ((e->icc == NULL && e->icc_size != 0U) || (e->exif == NULL && e->exif_size != 0U) ||
        (e->xmp == NULL && e->xmp_size != 0U)) {
        return false;
    }
    return are_numbers_sound(e) && fits_srgb(e) && (!has_screen(e) || has_cicp(e)) &&
           (e->icc_size == 0U || is_profile(e->icc, e->icc_size, is_grey ? "GRAY" : "RGB ")) &&
           (e->exif_size == 0U || is_exif(e->exif, e->exif_size)) &&
           (e->xmp_size == 0U || memchr(e->xmp, 0, e->xmp_size) == NULL);
}

bool pag_extras_are_long(const pagella_extras *e) {
    return e != NULL && (e->icc_size > MOST_PART || e->exif_size > MOST_PART || e->xmp_size > MOST_PART);
}

/* A chunk of numbers of 32 bits. */
static size_t write_numbers(uint8_t *to, const char *name, const uint32_t *numbers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        pag_store_number(to + PAG_CHUNK_HEAD + (size_t)i * 4U, numbers[i]);
    }
    return pag_end_chunk(to, name, (size_t)count * 4U);
}

static size_t write_all_numbers(const pagella_extras *e, uint8_t *to) {
    uint8_t *const start = to;
    if (has_cicp(e)) {
        const uint8_t cicp[4] = {e->primaries, e->transfer, 0, e->is_narrow ? 0 : 1};
        memcpy(to + PAG_CHUNK_HEAD, cicp, sizeof cicp);
        to += pag_end_chunk(to, "cICP", sizeof cicp);
    }
    if (e->srgb != PAGELLA_NOT_SAID) {
        to[PAG_CHUNK_HEAD] = (uint8_t)(e->srgb - PAGELLA_SRGB_PERCEPTUAL);
        to += pag_end_chunk(to, "sRGB", 1);
    }
    if (e->gamma != 0U) {
        to += write_numbers(to, "gAMA", &e->gamma, 1);
    }
    if (has_chromaticities(e)) {
        to += write_numbers(to, "cHRM", e->chromaticities, 8);
    }
    if (has_screen(e)) {
        uint8_t *p = to + PAG_CHUNK_HEAD;
        for (int i = 0; i < 8; ++i) {
            p[2 * i] = (uint8_t)(e->screen_chromaticities[i] >> 8U);
            p[2 * i + 1] = (uint8_t)e->screen_chromaticities[i];
        }
        pag_store_number(p + 16, e->screen_most);
        pag_store_number(p + 20, e->screen_least);
        to += pag_end_chunk(to, "mDCV", 24);
    }
    if (e->brightest_pixel != 0U || e->brightest_average != 0U) {
        const uint32_t light[2] = {e->brightest_pixel, e->brightest_average};
        to += write_numbers(to, "cLLI", light, 2);
    }
    if (e->density_x != 0U || e->density_y != 0U) {
        pag_store_number(to + PAG_CHUNK_HEAD, e->density_x);
        pag_store_number(to + PAG_CHUNK_HEAD + 4, e->density_y);
        to[PAG_CHUNK_HEAD + 8] = e->is_per_metre ? 1 : 0;
        to += pag_end_chunk(to, "pHYs", 9);
    }
    return (size_t)(to - start);
}

/* Compresses a profile into a chunk. */
static bool write_profile(const uint8_t *profile, size_t size, pag_buffer *to) {
    pag_deflate *coder = pag_deflate_new(size, false);
    uint8_t *copy = calloc(size + 2U * PAG_DEFLATE_AROUND, 1);
    uint8_t *chunk = malloc(NUMBERS_ROOM + pag_deflate_bound(size));
    bool is_fine = coder != NULL && copy != NULL && chunk != NULL;
    if (is_fine) {
        uint8_t *bytes = copy + PAG_DEFLATE_AROUND;
        memcpy(bytes, profile, size);
        uint8_t *p = chunk + PAG_CHUNK_HEAD;
        memcpy(p, profile_name, sizeof profile_name);
        p += sizeof profile_name;
        *p++ = 0; /* the only way of compression */
        *p++ = 0x78;
        *p++ = 0x01;
        const pag_lines lines = {.bytes = bytes, .size = size, .line = size, .step = 1};
        p += pag_deflate_piece(coder, &lines, true, p);
        pag_store_number(p, pag_adler(1, bytes, size));
        is_fine =
            pag_buffer_add(to, chunk, pag_end_chunk(chunk, "iCCP", (size_t)(p + PAG_ADLER - chunk) - PAG_CHUNK_HEAD));
    }
    free(chunk);
    free(copy);
    pag_deflate_free(coder);
    return is_fine;
}

/* A chunk of bytes behind some that always stand in front. */
static bool write_note(const char *name, const uint8_t *front, size_t front_size, const uint8_t *note, size_t size,
                       pag_buffer *to) {
    uint8_t head[PAG_CHUNK_HEAD];
    uint8_t end[PAG_CHUNK_END];
    pag_store_number(head, (uint32_t)(front_size + size));
    memcpy(head + 4, name, 4);
    pag_store_number(end, pag_crc(pag_crc(pag_crc(0, head + 4, 4), front, front_size), note, size));
    return pag_buffer_add(to, head, sizeof head) && pag_buffer_add(to, front, front_size) &&
           pag_buffer_add(to, note, size) && pag_buffer_add(to, end, sizeof end);
}

bool pag_extras_write(const pagella_extras *e, pag_buffer *to) {
    if (e == NULL) {
        return true;
    }
    uint8_t numbers[NUMBERS_ROOM];
    return pag_buffer_add(to, numbers, write_all_numbers(e, numbers)) &&
           (e->icc_size == 0U || write_profile(e->icc, e->icc_size, to)) &&
           (e->exif_size == 0U || write_note("eXIf", xmp_front, 0, e->exif, e->exif_size, to)) &&
           (e->xmp_size == 0U || write_note("iTXt", xmp_front, XMP_FRONT, e->xmp, e->xmp_size, to));
}

/* Bytes of the file, or some that were made. */
typedef struct part {
    const uint8_t *bytes;
    size_t size;
    uint8_t *made; /* to be freed, or null */
    size_t room; /* of what was made */
} part;

typedef struct found {
    pagella_extras numbers;
    part icc, exif, xmp;
    size_t memory; /* that may still be taken */
    pag_kind kind;
    bool has_list; /* a list of colours was there, and what follows it does not say what they mean */
    pagella_status status;
} found;

/* Memory for more bytes, which may stand beside the old one for a moment. False when the limit or the system forbids. */
static bool grow(found *f, part *made, size_t room) {
    if (f->memory < 2U * PAG_BEHIND || f->memory - 2U * PAG_BEHIND <= made->size) {
        f->status = PAGELLA_TOO_LARGE;
        return false;
    }
    const size_t left = f->memory - 2U * PAG_BEHIND;
    room = ((room < left) ? room : left) + 2U * PAG_BEHIND;
    uint8_t *more = realloc(made->made, room);
    if (more == NULL) {
        f->status = PAGELLA_NO_MEMORY;
        return false;
    }
    f->memory = f->memory + made->room - room;
    *made = (part){.bytes = more, .size = made->size, .made = more, .room = room};
    return true;
}

static void drop_part(found *f, part *made) {
    f->memory += made->room;
    free(made->made);
    *made = (part){0};
}

/* Reads a zlib stream, which a profile begins with its own size. False when it is damaged or too large. */
static bool unpack(found *f, const uint8_t *data, size_t size, bool has_size, part *to) {
    if (size < PAG_ZLIB_HEAD || !pag_is_zlib_head(data)) {
        return false;
    }
    if (f->memory < sizeof(pag_inflate)) {
        f->status = PAGELLA_TOO_LARGE;
        return false;
    }
    pag_inflate *z = calloc(1, sizeof *z);
    if (z == NULL) {
        f->status = PAGELLA_NO_MEMORY;
        return false;
    }
    f->memory -= sizeof *z;
    z->in = (pag_in){.next = data + PAG_ZLIB_HEAD, .end = data + size};
    part made = {0};
    size_t most = SIZE_MAX;
    bool is_fine = true;
    for (size_t room = FIRST_ROOM; is_fine && z->block != PAG_ENDED && made.size < most; room *= 2U) {
        is_fine = grow(f, &made, (room < most) ? room : most) &&
                  pag_inflate_until(z, made.made, &made.size, made.room - 2U * PAG_BEHIND);
        most = (is_fine && has_size && made.size >= 4U) ? pag_number(made.made) : most;
    }
    uint32_t adler = 0;
    is_fine = is_fine && made.size <= most && pag_inflate_finish(z, made.made, &made.size) && z->block == PAG_ENDED &&
              pag_inflate_trailer(z, &adler) && pag_is_whole(pag_adler(1, made.made, made.size), adler);
    free(z);
    f->memory += sizeof *z;
    if (!is_fine) {
        drop_part(f, &made);
        return false;
    }
    *to = made;
    return true;
}

static void read_profile(found *f, const uint8_t *p, uint32_t length) {
    const uint8_t *end = memchr(p, 0, (length < MOST_NAME + 1U) ? length : MOST_NAME + 1U);
    const size_t front = (end != NULL) ? (size_t)(end - p) + 2U : 0U;
    if (f->icc.size != 0U || front <= 2U || front > length || p[front - 1U] != 0U) {
        return;
    }
    part made = {0};
    const bool is_grey = f->kind == PAG_GREY || f->kind == PAG_GREY_ALPHA;
    if (unpack(f, p + front, length - front, true, &made)) {
        if (is_profile(made.bytes, made.size, is_grey ? "GRAY" : "RGB ")) {
            f->icc = made;
        } else {
            drop_part(f, &made);
        }
    }
}

static void read_xmp(found *f, const uint8_t *p, uint32_t length) {
    if (f->xmp.size != 0U || length < XMP_FRONT || memcmp(p, xmp_front, XMP_NAME) != 0) {
        return;
    }
    const bool is_packed = p[XMP_NAME] == 1U;
    if (p[XMP_NAME] > 1U || (is_packed && p[XMP_NAME + 1] != 0U)) { /* only one way of compression has a number */
        return;
    }
    size_t at = XMP_NAME + 2;
    for (int i = 0; i < 2; ++i) { /* the language and the translated name */
        const uint8_t *end = (at < length) ? memchr(p + at, 0, length - at) : NULL;
        if (end == NULL) {
            return;
        }
        at = (size_t)(end - p) + 1U;
    }
    part made = {.bytes = p + at, .size = length - at};
    if (is_packed && !unpack(f, p + at, length - at, false, &made)) {
        return;
    }
    if (made.size != 0U && memchr(made.bytes, 0, made.size) == NULL) {
        f->xmp = made;
    } else {
        drop_part(f, &made);
    }
}

/* Numbers that a file has twice stay as they were first. */
static void read_numbers(pagella_extras *e, const uint8_t *chunk, uint32_t length) {
    const uint8_t *p = chunk + PAG_CHUNK_HEAD;
    if (pag_is_named(chunk, "cICP") && length == 4U && p[2] == 0U && p[3] <= 1U && !has_cicp(e)) {
        e->primaries = p[0];
        e->transfer = p[1];
        e->is_narrow = p[3] == 0U;
    } else if (pag_is_named(chunk, "sRGB") && length == 1U && p[0] < 4U && e->srgb == PAGELLA_NOT_SAID) {
        e->srgb = (pagella_srgb)(PAGELLA_SRGB_PERCEPTUAL + p[0]);
    } else if (pag_is_named(chunk, "gAMA") && length == 4U && e->gamma == 0U) {
        e->gamma = pag_number(p);
    } else if (pag_is_named(chunk, "cHRM") && length == 32U && !has_chromaticities(e)) {
        for (int i = 0; i < 8; ++i) {
            e->chromaticities[i] = pag_number(p + (size_t)i * 4U);
        }
    } else if (pag_is_named(chunk, "mDCV") && length == 24U && !has_screen(e)) {
        for (int i = 0; i < 8; ++i) {
            e->screen_chromaticities[i] = (uint16_t)pag_pair(p + (size_t)i * 2U);
        }
        e->screen_most = pag_number(p + 16);
        e->screen_least = pag_number(p + 20);
    } else if (pag_is_named(chunk, "cLLI") && length == 8U && (e->brightest_pixel | e->brightest_average) == 0U) {
        e->brightest_pixel = pag_number(p);
        e->brightest_average = pag_number(p + 4);
    } else if (pag_is_named(chunk, "pHYs") && length == 9U && p[8] <= 1U && (e->density_x | e->density_y) == 0U) {
        e->density_x = pag_number(p);
        e->density_y = pag_number(p + 4);
        e->is_per_metre = p[8] == 1U && (e->density_x | e->density_y) != 0U;
    }
}

static void read_part(found *f, const uint8_t *chunk, uint32_t length, bool is_before_pixels) {
    const uint8_t *p = chunk + PAG_CHUNK_HEAD;
    if (pag_is_named(chunk, "iTXt")) {
        read_xmp(f, p, length);
    } else if (pag_is_named(chunk, "eXIf")) { /* older files may have it behind the pixels */
        if (f->exif.size == 0U && is_exif(p, length)) {
            f->exif = (part){.bytes = p, .size = length};
        }
    } else if (is_before_pixels && !f->has_list && pag_is_named(chunk, "iCCP")) {
        read_profile(f, p, length);
    } else if (is_before_pixels && (!f->has_list || pag_is_named(chunk, "pHYs"))) {
        /* Numbers that make no sense are as if they were not there. */
        pagella_extras more = f->numbers;
        read_numbers(&more, chunk, length);
        if (are_numbers_sound(&more)) {
            f->numbers = more;
        }
    }
}

static void read_parts(found *f, const uint8_t *file, size_t size, size_t pixels) {
    size_t at = PAG_SIGNATURE;
    while (f->status == PAGELLA_OK && size - at >= PAG_CHUNK_HEAD + PAG_CHUNK_END) {
        const uint8_t *chunk = file + at;
        const uint32_t length = pag_number(chunk);
        if (length > size - at - PAG_CHUNK_HEAD - PAG_CHUNK_END || pag_is_named(chunk, "IEND")) {
            return;
        }
        f->has_list = f->has_list || pag_is_named(chunk, "PLTE");
        const bool is_note = (chunk[4] & 0x20U) != 0U; /* which nobody needs to see the picture */
        if (is_note && pag_is_sound(chunk, length)) {
            read_part(f, chunk, length, at < pixels);
        }
        at += (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
}

static const uint8_t *put_part(uint8_t **to, const part *p) {
    const uint8_t *at = *to;
    if (p->size == 0U) {
        return NULL;
    }
    memcpy(*to, p->bytes, p->size);
    *to += p->size;
    return at;
}

/* Puts all that was found into one block. */
static pagella_status gather(const found *f, pagella_extras **extras) {
    const uint64_t size = (uint64_t)sizeof(pagella_extras) + f->icc.size + f->exif.size + f->xmp.size;
    if (size > f->memory || f->icc.size > MOST_PART || f->exif.size > MOST_PART || f->xmp.size > MOST_PART) {
        return PAGELLA_TOO_LARGE;
    }
    pagella_extras *e = malloc((size_t)size);
    if (e == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    *e = f->numbers;
    if (!has_cicp(e)) {
        e->screen_most = 0;
        e->screen_least = 0;
        memset(e->screen_chromaticities, 0, sizeof e->screen_chromaticities);
    }
    if (!fits_srgb(e)) { /* older ways to say the same, which are wrong */
        e->gamma = 0;
        memset(e->chromaticities, 0, sizeof e->chromaticities);
    }
    uint8_t *to = (uint8_t *)(e + 1);
    e->icc = put_part(&to, &f->icc);
    e->icc_size = f->icc.size;
    e->exif = put_part(&to, &f->exif);
    e->exif_size = f->exif.size;
    e->xmp = put_part(&to, &f->xmp);
    e->xmp_size = f->xmp.size;
    *extras = e;
    return PAGELLA_OK;
}

pagella_status pagella_read_extras(const uint8_t *file, size_t size, const pagella_options *options,
                                   pagella_extras **extras) {
    if (file == NULL || extras == NULL) {
        return PAGELLA_BAD_ARGUMENT;
    }
    pag_head head;
    const pagella_status status = pag_read_head(file, size, &head);
    if (status != PAGELLA_OK) {
        return status;
    }
    found f = {.kind = head.kind, .memory = (size_t)pag_memory_limit(&head, options)};
    read_parts(&f, file, size, head.pixels);
    if (f.status == PAGELLA_OK) {
        f.status = gather(&f, extras);
    }
    free(f.icc.made);
    free(f.xmp.made);
    return f.status;
}
