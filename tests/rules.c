/* rules [name]: single rules of the format and of the header, each with a file or a call that is made for it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "chunks.h"
#include "odd_stream.h"
#include "pagella.h"
#include "sums.h"

typedef struct bytes {
    uint8_t *at;
    size_t size, room;
} bytes;

static void add(bytes *b, const void *data, size_t size) {
    if (b->room - b->size < size) {
        b->room = (b->room + size) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    memcpy(b->at + b->size, data, size);
    b->size += size;
}

static void add_chunk(bytes *b, const char *name, const uint8_t *data, size_t size) {
    uint8_t *chunk = malloc(size + PAG_CHUNK_HEAD + PAG_CHUNK_END);
    CHECK(chunk != NULL);
    if (size != 0U) {
        memcpy(chunk + PAG_CHUNK_HEAD, data, size);
    }
    add(b, chunk, pag_end_chunk(chunk, name, size));
    free(chunk);
}

/* The place of a chunk, counted from 0, which has to be there. */
static size_t find(const bytes *b, const char *name, uint32_t index) {
    for (size_t at = PAG_SIGNATURE;; at += (size_t)pag_number(b->at + at) + PAG_CHUNK_HEAD + PAG_CHUNK_END) {
        CHECK(b->size - at >= PAG_CHUNK_HEAD + PAG_CHUNK_END);
        if (pag_is_named(b->at + at, name) && index-- == 0U) {
            return at;
        }
    }
}

static bool has(const bytes *b, const char *name) {
    for (size_t at = PAG_SIGNATURE; at < b->size;
         at += (size_t)pag_number(b->at + at) + PAG_CHUNK_HEAD + PAG_CHUNK_END) {
        if (pag_is_named(b->at + at, name)) {
            return true;
        }
    }
    return false;
}

/* The same file with more at a place. */
static bytes put_in(const bytes *b, size_t at, const bytes *more) {
    bytes made = {0};
    add(&made, b->at, at);
    add(&made, more->at, more->size);
    add(&made, b->at + at, b->size - at);
    return made;
}

static bytes write_with(const uint8_t *pixels, uint32_t width, uint32_t height, const pagella_extras *extras) {
    const pagella_picture picture = {pixels, (size_t)width * 3U, width, height, PAGELLA_RGB};
    bytes b = {0};
    CHECK(pagella_write(&picture, &(pagella_options){.extras = extras}, &b.at, &b.size) == PAGELLA_OK);
    return b;
}

static pagella_extras *extras_of(const bytes *b) {
    pagella_extras *e = NULL;
    CHECK(pagella_read_extras(b->at, b->size, NULL, &e) == PAGELLA_OK);
    return e;
}

static const uint8_t four[12] = {1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3};
static const uint8_t few[12] = {1, 2, 3, 200, 100, 7, 1, 2, 3, 9, 8, 7};

static pagella_status try_extras(const pagella_extras *e) {
    const pagella_picture picture = {few, 6, 2, 2, PAGELLA_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    const pagella_status status = pagella_write(&picture, &(pagella_options){.extras = e}, &file, &size);
    pagella_free(file);
    return status;
}

/* sRGB has one gamma and one set of chromaticities, and a file must not say others beside it. */
static void srgb(void) {
    pagella_extras e = {.srgb = PAGELLA_SRGB_PERCEPTUAL, .gamma = 45455};
    const uint32_t right[8] = {31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000};
    memcpy(e.chromaticities, right, sizeof right);
    CHECK(try_extras(&e) == PAGELLA_OK);
    e.chromaticities[3] += 1U;
    CHECK(try_extras(&e) == PAGELLA_BAD_ARGUMENT);
    CHECK(try_extras(&(pagella_extras){.srgb = PAGELLA_SRGB_PERCEPTUAL, .gamma = 100000}) == PAGELLA_BAD_ARGUMENT);
    const bytes plain = write_with(few, 2, 2, NULL);
    for (uint32_t way = 0; way < 2U; ++way) {
        bytes more = {0};
        if (way == 0U) {
            add_chunk(&more, "sRGB", (const uint8_t *)"\0", 1);
        }
        add_chunk(&more, "gAMA", (const uint8_t *)"\0\1\x86\xA0", 4);
        if (way == 1U) {
            add_chunk(&more, "sRGB", (const uint8_t *)"\0", 1);
        }
        bytes b = put_in(&plain, 33, &more);
        pagella_extras *back = extras_of(&b);
        CHECK(back->srgb == PAGELLA_SRGB_PERCEPTUAL && back->gamma == 0U && try_extras(back) == PAGELLA_OK);
        pagella_free(back);
        free(b.at);
        free(more.at);
    }
    pagella_free(plain.at);
}

/* A black pixel whose block lists so many distances, and uses the last one if it is told to. */
static pagella_status read_distances(uint32_t count, bool uses_last) {
    odd_code literals = {.symbols = 258};
    odd_code distances = {.symbols = count};
    literals.length[0] = 1;
    literals.length[256] = literals.length[257] = 2;
    distances.length[0] = distances.length[count - 1U] = 1;
    number_code(&literals);
    number_code(&distances);
    odd o = {0};
    put_bits(&o, 0x78, 8);
    put_bits(&o, 0x01, 8);
    put_bits(&o, 1U | 2U << 1U, 3);
    put_codes(&o, &literals, &distances);
    put_symbol(&o, &literals, 0);
    put_symbol(&o, &literals, 0);
    if (uses_last) {
        put_symbol(&o, &literals, 257);
        put_symbol(&o, &distances, count - 1U);
    }
    put_symbol(&o, &literals, 256);
    put_bits(&o, 0, (8U - o.count) & 7U);
    for (uint32_t i = 0; i < 4U; ++i) {
        put_bits(&o, pag_adler(1, (const uint8_t *)"\0", 2) >> (24U - 8U * i) & 255U, 8);
    }
    bytes b = {0};
    add(&b, "\x89PNG\r\n\x1A\n", 8);
    add_chunk(&b, "IHDR", (const uint8_t[13]){[3] = 1, [7] = 1, [8] = 8}, 13);
    add_chunk(&b, "IDAT", o.out, o.out_size);
    add_chunk(&b, "IEND", NULL, 0);
    uint8_t pixel = 7;
    const pagella_status status = pagella_read(b.at, b.size, NULL, PAGELLA_GREY, &pixel, 1);
    CHECK(status != PAGELLA_OK || pixel == 0U);
    free(b.at);
    free(o.out);
    return status;
}

/* Codes may list 32 distances, of which the last two must never occur. */
static void distances(void) {
    for (uint32_t count = 2; count <= 32U; ++count) {
        CHECK(read_distances(count, false) == PAGELLA_OK);
    }
    CHECK(read_distances(31, true) == PAGELLA_DAMAGED && read_distances(32, true) == PAGELLA_DAMAGED);
}

/* A file that ends within a chunk of pixels is cut off, even behind the last byte that the pixels need. */
static void cut(void) {
    enum { SIDE = 700 };
    uint8_t *pixels = malloc(SIDE * SIDE * 3);
    CHECK(pixels != NULL);
    for (uint32_t i = 0; i < SIDE * SIDE * 3U; ++i) {
        pixels[i] = (uint8_t)(i % 7U * (i / 9000U));
    }
    for (uint32_t side = 1; side <= SIDE; side += SIDE - 1U) { /* one piece, or some */
        const bytes b = write_with(pixels, side, side, NULL);
        for (size_t less = 1; less < 28U; ++less) {
            for (uint32_t threads = 1; threads < 6U; threads += 4U) {
                uint8_t *back = NULL;
                const pagella_options options = {.threads = threads};
                const pagella_status wanted = (less <= 12U) ? PAGELLA_OK : PAGELLA_CUT_OFF;
                CHECK(pagella_read_new(b.at, b.size - less, &options, PAGELLA_RGB, &back, NULL) == wanted);
                CHECK(back == NULL || memcmp(back, pixels, (size_t)side * side * 3U) == 0);
                pagella_free(back);
            }
        }
        pagella_free(b.at);
    }
    free(pixels);
}

/* An animation of pictures of one pixel, or of one picture after another with so many. */
static bytes write_moving(const uint8_t *pixels, uint32_t side, uint32_t frames) {
    pagella_animation_writer *w = NULL;
    bytes b = {0};
    CHECK(pagella_animation_writer_open(&(pagella_animation){side, side, 0}, NULL, &w) == PAGELLA_OK);
    for (uint32_t i = 0; i < frames; ++i) {
        const pagella_picture picture = {pixels + (size_t)i * side * side * 3U, (size_t)side * 3U, side, side,
                                         PAGELLA_RGB};
        CHECK(pagella_animation_writer_add(w, &picture, 100) == PAGELLA_OK);
    }
    CHECK(pagella_animation_writer_finish(w, &b.at, &b.size) == PAGELLA_OK);
    pagella_animation_writer_close(w);
    return b;
}

static pagella_player *play(const bytes *b) {
    pagella_player *player = NULL;
    CHECK(pagella_player_open(b->at, b->size, NULL, PAGELLA_RGB, &player) == PAGELLA_OK);
    return player;
}

/* Frames behind the last one that the file counts are damage, and those before it are still given. */
static void surplus(void) {
    for (uint32_t said = 1; said <= 2U; ++said) {
        const bytes b = write_moving(few, 1, 3);
        uint8_t *chunk = b.at + find(&b, "acTL", 0);
        pag_store_number(chunk + PAG_CHUNK_HEAD, said);
        (void)pag_end_chunk(chunk, "acTL", 8);
        pagella_player *player = play(&b);
        uint8_t pixel[3];
        pagella_shown shown;
        for (uint32_t i = 0; i < said; ++i) {
            CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_OK && !shown.is_end);
            CHECK(memcmp(pixel, few + (size_t)i * 3U, 3) == 0);
        }
        CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_DAMAGED);
        CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_DAMAGED);
        pagella_player_close(player);
        pagella_free(b.at);
    }
}

/* Frames of 1 / 48 of a second: three of them are 62.5 milliseconds, and times do not drift. */
static void times(void) {
    const bytes b = write_moving(few, 1, 4);
    for (uint32_t i = 0; i < 4U; ++i) {
        uint8_t *chunk = b.at + find(&b, "fcTL", i);
        memcpy(chunk + PAG_CHUNK_HEAD + 20, (i < 3U) ? "\0\1\0\x30" : "\0\1\0\7", 4);
        (void)pag_end_chunk(chunk, "fcTL", 26);
    }
    static const uint64_t starts[5] = {0, 21, 42, 63, 205}; /* the last one ends at 205.357 */
    pagella_player *player = play(&b);
    uint8_t pixel[3];
    pagella_shown shown;
    for (uint32_t i = 0; i < 5U; ++i) {
        CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_OK && shown.is_end == (i == 4U));
        CHECK(shown.start == starts[i]);
    }
    pagella_player_close(player);
    pagella_free(b.at);
}

/* So many frames of 65535 seconds that nanoseconds of them have no place in 64 bits. */
static void centuries(void) {
    enum { FRAMES = 281500 };
    const bytes two = write_moving(few, 1, 2);
    const size_t control = find(&two, "fcTL", 1);
    const size_t pixels = find(&two, "fdAT", 0);
    const size_t end = find(&two, "IEND", 0);
    bytes b = {.room = (end - control) * (FRAMES + 2U)};
    b.at = malloc(b.room);
    CHECK(b.at != NULL);
    add(&b, two.at, control);
    pag_store_number(b.at + find(&b, "acTL", 0) + PAG_CHUNK_HEAD, FRAMES);
    (void)pag_end_chunk(b.at + find(&b, "acTL", 0), "acTL", 8);
    for (uint32_t i = 1; i < FRAMES; ++i) {
        const size_t at = b.size;
        add(&b, two.at + control, end - control);
        pag_store_number(b.at + at + PAG_CHUNK_HEAD, 2U * i - 1U);
        memcpy(b.at + at + PAG_CHUNK_HEAD + 20, "\xFF\xFF\0\1", 4);
        (void)pag_end_chunk(b.at + at, "fcTL", 26);
        uint8_t *data = b.at + at + (pixels - control);
        pag_store_number(data + PAG_CHUNK_HEAD, 2U * i);
        (void)pag_end_chunk(data, "fdAT", pag_number(data));
    }
    add(&b, two.at + end, two.size - end);
    pagella_player *player = play(&b);
    uint8_t pixel[3];
    pagella_shown shown;
    uint64_t start = 0;
    for (uint32_t i = 0; i < FRAMES; ++i) {
        CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_OK && shown.start == start);
        CHECK(shown.milliseconds == (i == 0U ? 100U : 65535000U));
        start += shown.milliseconds;
    }
    CHECK(pagella_player_next(player, pixel, 3, &shown) == PAGELLA_OK && shown.is_end && shown.start == start);
    pagella_player_close(player);
    free(b.at);
    pagella_free(two.at);
}

/* What says what colours mean has to stand in front of the list of colours, and is not there behind it. */
static void order(void) {
    static uint8_t pixels[40 * 40 * 3];
    for (uint32_t i = 0; i < 40U * 40U; ++i) { /* noise of two colours, for which there is a list */
        pixels[i * 3U] = 9;
        pixels[i * 3U + 1U] = (uint8_t)(any(2) * 200U);
    }
    const bytes plain = write_with(pixels, 40, 40, NULL);
    bytes more = {0};
    add_chunk(&more, "gAMA", (const uint8_t *)"\0\1\x86\xA0", 4);
    add_chunk(&more, "pHYs", (const uint8_t *)"\0\0\0\1\0\0\0\2\0", 9);
    for (uint32_t way = 0; way < 2U; ++way) {
        bytes b = put_in(&plain, find(&plain, way == 0U ? "PLTE" : "IDAT", 0), &more);
        pagella_info info;
        CHECK(pagella_read_info(b.at, b.size, &info) == PAGELLA_OK && info.has_colours == (way == 0U));
        pagella_extras *e = extras_of(&b);
        CHECK(e->gamma == (way == 0U ? 100000U : 0U) && e->density_y == 2U);
        pagella_free(e);
        free(b.at);
    }
    free(more.at);
    pagella_free(plain.at);
}

/* Exif and profiles that end before their own heads do, or before what these promise. */
static void wrappers(void) {
    static const uint8_t exif[8] = {'I', 'I', 42, 0, 8};
    CHECK(try_extras(&(pagella_extras){.exif = exif, .exif_size = 8}) == PAGELLA_OK);
    for (size_t size = 1; size < 8U; ++size) {
        CHECK(try_extras(&(pagella_extras){.exif = exif, .exif_size = size}) == PAGELLA_BAD_ARGUMENT);
    }
    const bytes plain = write_with(few, 2, 2, NULL);
    bytes more = {0};
    add_chunk(&more, "eXIf", exif, 4);
    bytes b = put_in(&plain, 33, &more);
    pagella_extras *e = extras_of(&b);
    CHECK(e->exif == NULL && e->exif_size == 0U);
    pagella_free(e);
    free(b.at);
    free(more.at);
    pagella_free(plain.at);
    uint8_t icc[156] = {0};
    memcpy(icc + 16, "RGB ", 4);
    memcpy(icc + 36, "acsp", 4);
    for (uint32_t size = 128; size <= sizeof icc; size += 4U) {
        for (uint32_t parts = 0; parts < 4U; ++parts) {
            pag_store_number(icc, size);
            pag_store_number(icc + 128, parts);
            const bool is_whole = size >= 132U + parts * 12U;
            CHECK(try_extras(&(pagella_extras){.icc = icc, .icc_size = size}) ==
                  (is_whole ? PAGELLA_OK : PAGELLA_BAD_ARGUMENT));
        }
    }
}

/* All that is read can be written again, or is too large to be read. */
static void large_note(void) {
    const size_t length = ((size_t)1 << 30U) + 1U;
    const bytes plain = write_with(few, 2, 2, NULL);
    const size_t end = plain.size - 12U;
    uint8_t *file = calloc(length + plain.size + 12U, 1);
    if (file == NULL) { /* a machine without so much */
        pagella_free(plain.at);
        return;
    }
    memcpy(file, plain.at, end);
    memcpy(file + end + PAG_CHUNK_HEAD, "II*\0", 4);
    const size_t size = end + pag_end_chunk(file + end, "eXIf", length);
    pagella_extras *e = NULL;
    const pagella_options options = {.memory = SIZE_MAX};
    const pagella_status status = pagella_read_extras(file, size, &options, &e);
    CHECK(status == PAGELLA_TOO_LARGE || (status == PAGELLA_OK && try_extras(e) == PAGELLA_OK));
    pagella_free(e);
    free(file);
    pagella_free(plain.at);
}

/* A still picture of 16 bits needs one canvas and not three. */
static void canvas(void) {
    enum { SIDE = 500 };
    uint16_t *pixels = calloc(SIDE * SIDE * 4, 2);
    CHECK(pixels != NULL);
    for (uint32_t i = 0; i < SIDE * SIDE * 4U; ++i) {
        pixels[i] = (uint16_t)(i * 7U);
    }
    const pagella_picture picture = {(const uint8_t *)pixels, SIDE * 8, SIDE, SIDE, PAGELLA_RGBA16};
    bytes b = {0};
    CHECK(pagella_write(&picture, NULL, &b.at, &b.size) == PAGELLA_OK);
    const pagella_options options = {.threads = 1, .memory = SIDE * SIDE * 8 + 1000000};
    pagella_player *player = NULL;
    pagella_shown shown;
    uint16_t *back = calloc(SIDE * SIDE * 4, 2);
    CHECK(back != NULL);
    CHECK(pagella_player_open(b.at, b.size, &options, PAGELLA_RGBA16, &player) == PAGELLA_OK);
    CHECK(pagella_player_next(player, (uint8_t *)back, SIDE * 8, &shown) == PAGELLA_OK);
    CHECK(memcmp(back, pixels, SIDE * SIDE * 8) == 0);
    pagella_player_close(player);
    pagella_free(b.at);
    free(back);
    free(pixels);
}

/* The usual limit of memory grows with the picture. Here 16 bytes for each pixel and the rest have no place in 64 bits. */
static void vast(void) {
    static uint8_t note[100000] = "II*\0\10";
    bytes b = {0};
    uint8_t head[13] = {[8] = 8};
    pag_store_number(head, 1859964612U);
    pag_store_number(head + 4, 1859586194U);
    add(&b, "\x89PNG\r\n\x1A\n", 8);
    add_chunk(&b, "IHDR", head, sizeof head);
    add_chunk(&b, "eXIf", note, sizeof note);
    add_chunk(&b, "IDAT", NULL, 0);
    pagella_extras *e = extras_of(&b);
    CHECK(e->exif_size == sizeof note);
    pagella_free(e);
    free(b.at);
}

/* Two zeros take 26 bits with the codes that every reader knows, 29 and more with others, and 7 bytes without. */
static void codes(void) {
    const pagella_picture picture = {(const uint8_t *)"\0", 1, 1, 1, PAGELLA_GREY};
    bytes b = {0};
    CHECK(pagella_write(&picture, NULL, &b.at, &b.size) == PAGELLA_OK);
    CHECK(pag_number(b.at + find(&b, "IDAT", 0)) == PAG_ZLIB_HEAD + 4U + PAG_ADLER);
    pagella_free(b.at);
}

/* A list of one colour takes 15 bytes with its chunk, and four pixels without it less. A note does not matter. */
static void list(void) {
    static uint8_t note[5000];
    memset(note, 'a', sizeof note);
    const pagella_extras extras = {.xmp = note, .xmp_size = sizeof note};
    const bytes plain = write_with(four, 4, 1, NULL);
    const bytes noted = write_with(four, 4, 1, &extras);
    CHECK(!has(&plain, "PLTE") && !has(&noted, "PLTE"));
    CHECK(noted.size - plain.size == pag_number(noted.at + find(&noted, "iTXt", 0)) + 12U);
    pagella_free(plain.at);
    pagella_free(noted.at);
}

/* Plays what was written from such pictures. */
static void check_moving(const bytes *b, const uint8_t *pixels, uint32_t side, uint32_t frames) {
    const size_t size = (size_t)side * side * 3U;
    uint8_t *back = malloc(size);
    CHECK(back != NULL);
    pagella_player *player = play(b);
    pagella_shown shown;
    for (uint32_t i = 0; i <= frames; ++i) {
        CHECK(pagella_player_next(player, back, (size_t)side * 3U, &shown) == PAGELLA_OK);
        CHECK(shown.is_end == (i == frames) && (shown.is_end || memcmp(back, pixels + i * size, size) == 0));
    }
    pagella_player_close(player);
    free(back);
}

/* The colour for pixels that stay is clear only when some frame has such pixels. If none has, a real colour can have its
 * place, and the last place falls away. */
static void hole(void) {
    enum { SIDE = 16, SIZE = SIDE * SIDE * 3 };
    bytes b = write_moving(few, 1, 2);
    CHECK(pag_number(b.at + find(&b, "PLTE", 0)) == 6U && !has(&b, "tRNS"));
    check_moving(&b, few, 1, 2);
    pagella_free(b.at);
    static uint8_t pixels[3][SIZE]; /* 255 colours, then others of them around a pixel that stays, then the 256th */
    for (uint32_t i = 0; i < SIDE * SIDE; ++i) {
        pixels[0][i * 3U] = (uint8_t)((i < 255U) ? i : 0U);
        pixels[0][i * 3U + 1U] = 77;
    }
    memcpy(pixels[1], pixels[0], SIZE);
    pixels[1][0] = 5;
    pixels[1][6] = 7;
    memcpy(pixels[2], pixels[1], SIZE);
    pixels[2][0] = 255;
    b = write_moving(pixels[0], SIDE, 2);
    check_moving(&b, pixels[0], SIDE, 2);
    pagella_free(b.at);
    b = write_moving(pixels[0], SIDE, 3);
    check_moving(&b, pixels[0], SIDE, 3);
    CHECK(has(&b, "PLTE") && pag_number(b.at + find(&b, "PLTE", 0)) == 768U && !has(&b, "tRNS"));
    pagella_free(b.at);
    for (uint32_t i = 0; i < SIDE * SIDE; i += 2U) { /* every other pixel of noise changes */
        pixels[0][i * 3U] = (uint8_t)any(200);
        pixels[1][i * 3U] = (uint8_t)any(200);
        memcpy(pixels[0] + i * 3U + 3U, pixels[1] + i * 3U + 3U, 3);
    }
    b = write_moving(pixels[0], SIDE, 2);
    check_moving(&b, pixels[0], SIDE, 2);
    CHECK(has(&b, "tRNS"));
    pagella_free(b.at);
}

static const struct {
    const char *name;
    void (*check)(void);
} rules[] = {
    {"srgb", srgb},       {"distances", distances}, {"cut", cut},
    {"surplus", surplus}, {"times", times},         {"centuries", centuries},
    {"order", order},     {"wrappers", wrappers},   {"large_note", large_note},
    {"canvas", canvas},   {"vast", vast},           {"codes", codes},
    {"list", list},       {"hole", hole},
};

int main(int argc, char **argv) {
    uint32_t count = 0;
    for (size_t i = 0; i < sizeof rules / sizeof rules[0]; ++i) {
        if (argc < 2 || strcmp(argv[1], rules[i].name) == 0) {
            state = 1;
            rules[i].check();
            count += 1U;
        }
    }
    CHECK(count != 0U);
    printf("%u rules are kept\n", count);
    return 0;
}
