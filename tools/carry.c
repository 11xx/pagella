#include "carry.h"

#include <stdlib.h>
#include <string.h>

enum {
    SIGNATURE = 8,
    AROUND = 12, /* length, name and checksum of a chunk */
    COLOUR_KIND = 25, /* where the first chunk names the kind of colour; the bits stand before it */
    INDEXED = 3,
    HAS_COLOURS = 2, /* a bit in the kind */
    MAY_BE_COPIED = 0x20, /* a bit in the last letter of a name */
};

typedef struct chunk {
    const uint8_t *at; /* its length, with which it begins */
    size_t size; /* of all of it */
} chunk;

static uint32_t number_at(const uint8_t *p) {
    return (uint32_t)p[0] << 24U | (uint32_t)p[1] << 16U | (uint32_t)p[2] << 8U | p[3];
}

/* The chunk behind this one, which may be empty for the first. False at the end, or if the rest is no whole chunk. */
static bool next_chunk(const buffer *file, chunk *c) {
    const size_t at = (c->at == NULL) ? (size_t)SIGNATURE : (size_t)(c->at - file->data) + c->size;
    if (file->size < at || file->size - at < AROUND) {
        return false;
    }
    const uint32_t length = number_at(file->data + at);
    if (length > file->size - at - AROUND) {
        return false;
    }
    *c = (chunk){.at = file->data + at, .size = (size_t)length + AROUND};
    return true;
}

static bool is_named(const chunk *c, const char *name) {
    return memcmp(c->at + 4, name, 4) == 0;
}

static bool is_one_of(const chunk *c, const char *const *names) {
    while (*names != NULL && !is_named(c, *names)) {
        ++names;
    }
    return *names != NULL;
}

static bool is_sound(const chunk *c) {
    uint32_t crc = UINT32_MAX;
    for (const uint8_t *p = c->at + 4; p < c->at + c->size - 4; ++p) {
        crc ^= *p;
        for (int bit = 0; bit < 8; ++bit) {
            crc = crc >> 1U ^ (UINT32_C(0xEDB88320) & (0U - (crc & 1U)));
        }
    }
    return ~crc == number_at(c->at + c->size - 4);
}

bool has_kind_of_colours(const buffer *file) {
    return file->size > COLOUR_KIND && (file->data[COLOUR_KIND] & HAS_COLOURS) != 0U;
}

bool has_still_apart(const buffer *file) {
    chunk c = {0};
    while (next_chunk(file, &c) && !is_named(&c, "fcTL")) {
        if (is_named(&c, "IDAT")) {
            return true;
        }
    }
    return false;
}

typedef enum fate {
    PART_OF_PICTURE, /* the new file has its own */
    COLOURS, /* stand before all others, and mean nothing behind the pixels */
    NOTE,
    LOST,
} fate;

/* Two files with the same pixels, which may count them differently. */
typedef struct pair {
    const uint8_t *old;
    const uint8_t *made;
    bool are_moving;
} pair;

static bool have_same_kind(const pair *p) {
    return p->old[COLOUR_KIND] == p->made[COLOUR_KIND] && p->old[COLOUR_KIND - 1] == p->made[COLOUR_KIND - 1];
}

static fate fate_of(const chunk *c, const pair *p) {
    static const char *const picture[] = {"IHDR", "IDAT", "IEND", "tRNS", "piEC", NULL};
    static const char *const moving[] = {"acTL", "fcTL", "fdAT", NULL};
    static const char *const colours[] = {"iCCP", "sRGB", "gAMA", "cHRM", "cICP", "mDCV", "cLLI", NULL};
    static const char *const samples[] = {"sBIT", "bKGD", NULL}; /* are written as the pixels are */
    if (is_one_of(c, picture) || (is_named(c, "PLTE") && p->old[COLOUR_KIND] == INDEXED)) {
        return PART_OF_PICTURE;
    }
    if (is_one_of(c, moving)) {
        return p->are_moving ? PART_OF_PICTURE : LOST; /* an animation without frames is a still picture */
    }
    if (is_one_of(c, colours)) {
        return COLOURS;
    }
    if (is_one_of(c, samples)) {
        const bool fits = have_same_kind(p) && p->old[COLOUR_KIND] != INDEXED;
        return !fits ? LOST : is_named(c, "sBIT") ? COLOURS : NOTE;
    }
    return (is_named(c, "tIME") || (c->at[7] & MAY_BE_COPIED) != 0U) ? NOTE : LOST;
}

static void append(buffer *out, const chunk *c) {
    memcpy(out->data + out->size, c->at, c->size);
    out->size += c->size;
}

/* Room is left for saying that there are more. */
static void add_lost(const char *name, char *dropped, size_t room) {
    static const char more[] = " and more";
    const size_t used = strlen(dropped);
    if (strstr(dropped, name) != NULL || strstr(dropped, more) != NULL) {
        return;
    }
    if (used + strlen(name) + 2U + sizeof more > room) {
        memcpy(dropped + used, more, sizeof more);
        return;
    }
    (void)snprintf(dropped + used, room - used, "%s%s", (used != 0U) ? ", " : "", name);
}

/* Names a chunk once. */
static void name_lost(const chunk *c, char *dropped, size_t room) {
    char name[5] = {0};
    memcpy(name, c->at + 4, 4);
    for (int i = 0; i < 4; ++i) {
        const bool is_letter = (name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z');
        name[i] = is_letter ? name[i] : '?';
    }
    add_lost(name, dropped, room);
}

/* Whether a frame lasts for a number of milliseconds that is not whole. */
static bool has_odd_time(const chunk *c) {
    if (!is_named(c, "fcTL") || c->size != AROUND + 26U) {
        return false;
    }
    const uint8_t *p = c->at + 8 + 20;
    const uint32_t per_second = (uint32_t)p[2] << 8U | p[3];
    return ((uint32_t)p[0] << 8U | p[1]) * 1000U % ((per_second != 0U) ? per_second : 100U) != 0U;
}

/* Looks at all of the old file first. */
static const char *check(const buffer *old, const pair *p, char *dropped, size_t room) {
    chunk c = {0};
    size_t end = SIGNATURE;
    bool is_over = false;
    bool is_behind = false;
    bool has_odd_times = false;
    while (!is_over && next_chunk(old, &c)) {
        const fate what = fate_of(&c, p);
        end += c.size;
        is_over = is_named(&c, "IEND");
        if (what != PART_OF_PICTURE && !is_sound(&c)) {
            return "has a damaged chunk beside the pixels, and is left alone";
        }
        if (is_named(&c, "iCCP") && ((p->old[COLOUR_KIND] ^ p->made[COLOUR_KIND]) & HAS_COLOURS) != 0) {
            return "has a colour profile that its pixels would not fit any more, and is left alone";
        }
        is_behind = is_behind || is_named(&c, "IDAT");
        if (what == LOST || (what == COLOURS && is_behind)) {
            name_lost(&c, dropped, room);
        }
        has_odd_times = has_odd_times || (p->are_moving && has_odd_time(&c));
    }
    if (has_odd_times) {
        add_lost("parts of milliseconds", dropped, room);
    }
    if (!is_over) {
        return "has no end, and is left alone";
    }
    return (end == old->size) ? NULL : "has something behind the end of the picture, and is left alone";
}

/* Copies the chunks of one fate that stand before the pixels, or behind them. */
static void copy_some(const buffer *old, const pair *p, fate wanted, bool behind, buffer *out) {
    bool is_behind = false;
    for (chunk c = {0}; next_chunk(old, &c);) {
        is_behind = is_behind || is_named(&c, "IDAT");
        if (fate_of(&c, p) == wanted && is_behind == behind) {
            append(out, &c);
        }
    }
}

static bool is_moving(const buffer *file) {
    chunk c = {0};
    while (next_chunk(file, &c)) {
        if (is_named(&c, "acTL")) {
            return true;
        }
    }
    return false;
}

const char *carry_over(const buffer *old, const buffer *made, buffer *out, char *dropped, size_t room) {
    const pair p = {.old = old->data, .made = made->data, .are_moving = is_moving(made)};
    dropped[0] = '\0';
    const char *error = check(old, &p, dropped, room);
    if (error != NULL) {
        return error;
    }
    out->size = 0;
    out->data = malloc(old->size + made->size);
    if (out->data == NULL) {
        return "needs more memory than there is";
    }
    memcpy(out->data, made->data, SIGNATURE);
    out->size = SIGNATURE;
    bool has_pixels = false;
    for (chunk c = {0}; next_chunk(made, &c);) {
        if (is_named(&c, "IDAT") && !has_pixels) {
            has_pixels = true;
            copy_some(old, &p, NOTE, false, out);
        } else if (is_named(&c, "IEND")) {
            copy_some(old, &p, NOTE, true, out);
        }
        if (!is_named(&c, "iCCP")) { /* that of the old file is taken as it is */
            append(out, &c);
        }
        if (is_named(&c, "IHDR")) {
            copy_some(old, &p, COLOURS, false, out);
        }
    }
    return NULL;
}
