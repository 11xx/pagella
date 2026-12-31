/* traps: files made by hand, each for one place of the reader where a small lie could do harm, or where a rare truth
 * could be taken for a lie. And a picture that is too wide for some machines. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "chunks.h"
#include "odd_stream.h"
#include "pagella.h"
#include "sums.h"

enum {
    WINDOW = 32768,
    WORK = 192 * 1024, /* what the reader unpacks at once */
};

typedef struct file {
    uint8_t *at;
    size_t size;
} file;

static void add(file *f, const char *name, const void *data, size_t size) {
    f->at = realloc(f->at, f->size + size + 12U);
    CHECK(f->at != NULL);
    memmove(f->at + f->size + 8U, (size != 0U) ? data : f->at, size);
    f->size += pag_end_chunk(f->at + f->size, name, size);
}

static file begin(uint32_t width, uint32_t height, uint8_t bits, pag_kind kind) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    file f = {.at = malloc(8), .size = 8};
    CHECK(f.at != NULL);
    memcpy(f.at, signature, 8);
    uint8_t head[13] = {[8] = bits, [9] = (uint8_t)kind};
    pag_store_number(head, width);
    pag_store_number(head + 4, height);
    add(&f, "IHDR", head, sizeof head);
    return f;
}

/* In the codes that the format brings along. */
static void put_literal(odd *o, uint32_t byte) {
    for (uint32_t i = 8; i > 0U; --i) {
        put_bits(o, (0x30U + byte) >> (i - 1U) & 1U, 1);
    }
}

/* The byte before, 258 times. */
static void put_run(odd *o) {
    put_bits(o, 0xA3, 8);
    put_bits(o, 0, 5);
}

/* Rows that end behind the bytes that are unpacked at once, and more copies behind them that nobody needs. */
static void go_on_behind_the_rows(void) {
    const uint32_t size = WINDOW + WORK + 256U;
    file f = begin(1, size / 2U, 8, PAG_GREY);
    uint8_t numbers[26] = {[3] = 1};
    add(&f, "acTL", numbers, 8);
    add(&f, "IDAT", numbers, 8); /* a still picture that nobody asks for */
    memset(numbers, 0, sizeof numbers);
    pag_store_number(numbers + 4, 1);
    pag_store_number(numbers + 8, size / 2U);
    add(&f, "fcTL", numbers, sizeof numbers);
    odd o = {0};
    put_bits(&o, 0x01000000U, 32);
    put_bits(&o, 0x0178, 16);
    put_bits(&o, 3, 3);
    for (uint32_t i = 0; i < size % 258U; ++i) {
        put_literal(&o, 0);
    }
    for (uint32_t i = 0; i < size / 258U + 40U; ++i) {
        put_run(&o);
    }
    add(&f, "fdAT", o.out, o.out_size);
    add(&f, "IEND", NULL, 0);
    pagella_player *player = NULL;
    pagella_shown shown;
    uint8_t *pixels = malloc(size / 2U);
    CHECK(pixels != NULL && pagella_player_open(f.at, f.size, NULL, PAGELLA_GREY, &player) == PAGELLA_OK);
    CHECK(pagella_player_next(player, pixels, 1, &shown) == PAGELLA_OK && pixels[size / 2U - 1U] == 0);
    pagella_player_close(player);
    free(pixels);
    free(o.out);
    free(f.at);
}

/* A row has 2^32 + 20 bytes in the memory of the player, which are 20 for a careless machine of 32 bits. */
static void play_wide(void) {
    file f = begin((1U << 30U) + 5U, 1, 8, PAG_GREY);
    add(&f, "acTL", (const uint8_t[8]){[3] = 1}, 8);
    add(&f, "IDAT", NULL, 0);
    pagella_player *player = NULL;
    const pagella_options options = {.memory = 1U << 20U};
    CHECK(pagella_player_open(f.at, f.size, &options, PAGELLA_GREY, &player) == PAGELLA_TOO_LARGE);
    free(f.at);
}

static bool draw_nothing(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    (void)context, (void)first_row;
    memset(pixels, 0, rows * stride);
    return true;
}

static bool drop_bytes(void *context, const uint8_t *data, size_t size) {
    (void)context, (void)data, (void)size;
    return true;
}

/* A row for which each thread needs a bit more than 2^32 bytes, which are few for a careless machine of 32 bits. */
static void write_wide(void) {
    const pagella_rows rows = {.read = draw_nothing, .width = 108000000, .height = 1, .layout = PAGELLA_RGBA16};
    if (sizeof(size_t) == 4U) { /* others may have that much */
        CHECK(pagella_write_rows(&rows, NULL, &(pagella_sink){drop_bytes, NULL}) == PAGELLA_NO_MEMORY);
    }
}

/* A stream of one stored block, behind some bytes. */
static void add_stored(file *f, const char *name, const void *front, size_t front_size, const uint8_t *raw,
                       size_t size) {
    odd o = {0};
    for (size_t i = 0; i < front_size; ++i) {
        put_bits(&o, ((const uint8_t *)front)[i], 8);
    }
    put_bits(&o, 0x0178, 16);
    put_bits(&o, 1, 8);
    put_bits(&o, (uint32_t)size, 16);
    put_bits(&o, ~(uint32_t)size, 16);
    for (size_t i = 0; i < size; ++i) {
        put_bits(&o, raw[i], 8);
    }
    const uint32_t adler = pag_adler(1, raw, size);
    for (uint32_t i = 4; i > 0U; --i) {
        put_bits(&o, adler >> (8U * (i - 1U)), 8);
    }
    add(f, name, o.out, o.out_size);
    free(o.out);
}

typedef struct chunk {
    const char *name, *data;
    size_t size;
} chunk;

/* Two pixels by index, behind a table of two colours and up to two chunks that say which of them are clear. */
static void see_through(chunk first, chunk second, uint8_t alpha, uint8_t next_alpha) {
    file f = begin(2, 1, 8, PAG_INDEXED);
    add(&f, "PLTE", "abcdef", 6);
    add(&f, first.name, first.data, first.size);
    if (second.name != NULL) {
        add(&f, second.name, second.data, second.size);
    }
    add_stored(&f, "IDAT", NULL, 0, (const uint8_t[3]){0, 0, 1}, 3);
    add(&f, "IEND", NULL, 0);
    uint8_t pixels[8];
    pagella_info info;
    CHECK(pagella_read_info(f.at, f.size, &info) == PAGELLA_OK);
    CHECK(info.has_alpha == ((alpha & next_alpha) != 255U));
    CHECK(pagella_read(f.at, f.size, NULL, PAGELLA_RGBA, pixels, 8) == PAGELLA_OK);
    CHECK(pixels[3] == alpha && pixels[7] == next_alpha);
    free(f.at);
}

static void see_through_colours(void) {
    see_through((chunk){"tRNS", "\7\1", 2}, (chunk){0}, 7, 1);
    see_through((chunk){"tRNS", "\7", 1}, (chunk){0}, 7, 255);
    see_through((chunk){"tRNS", "\7\7\7", 3}, (chunk){0}, 255, 255);
    see_through((chunk){"tRNS", "", 0}, (chunk){0}, 255, 255);
    see_through((chunk){"tRNS", "\7", 1}, (chunk){"tRNS", "\1\1", 2}, 7, 255);
}

/* The last block has a code of one symbol, its end, and none for distances. */
static void end_alone(void) {
    file f = begin(1, 1, 8, PAG_GREY);
    odd o = {0};
    put_bits(&o, 0x0178, 16);
    put_bits(&o, 0, 8);
    put_bits(&o, 0xFFFD0002U, 32);
    put_bits(&o, 0x7700, 16);
    put_bits(&o, 5, 3);
    put_bits(&o, 0, 10);
    put_bits(&o, 14, 4); /* 18 lengths for the code of lengths: 1 bit for 18, 2 bits for 0 and for 1 */
    for (uint32_t i = 0; i < 18U; ++i) {
        put_bits(&o, (i == 2U) ? 1 : (i == 3U || i == 17U) ? 2 : 0, 3);
    }
    put_bits(&o, 0, 1);
    put_bits(&o, 127, 7); /* 138 zeros */
    put_bits(&o, 0, 1);
    put_bits(&o, 256 - 138 - 11, 7); /* the rest of them */
    put_bits(&o, 3, 2); /* the end has 1 bit */
    put_bits(&o, 1, 2); /* the only distance has none */
    put_bits(&o, 0, 1);
    put_bits(&o, 0, (8U - o.count) & 7U);
    const uint32_t adler = pag_adler(1, (const uint8_t[2]){0, 0x77}, 2);
    for (uint32_t i = 4; i > 0U; --i) {
        put_bits(&o, adler >> (8U * (i - 1U)), 8);
    }
    add(&f, "IDAT", o.out, o.out_size);
    uint8_t pixel = 0;
    CHECK(pagella_read(f.at, f.size, NULL, PAGELLA_GREY, &pixel, 1) == PAGELLA_OK && pixel == 0x77U);
    free(o.out);
    free(f.at);
}

/* A picture that says something about its colours, or has a note. */
static file with_chunks(chunk first, chunk second) {
    file f = begin(1, 1, 8, PAG_GREY);
    add(&f, first.name, first.data, first.size);
    if (second.name != NULL) {
        add(&f, second.name, second.data, second.size);
    }
    add_stored(&f, "IDAT", NULL, 0, (const uint8_t[2]){0, 1}, 2);
    return f;
}

/* Only one way of compression has a number. */
static void read_strange_text(void) {
    file f = with_chunks((chunk){"iTXt", "XML:com.adobe.xmp\0\1\1\0\0abc", 25}, (chunk){0});
    pagella_extras *e = NULL;
    CHECK(pagella_read_extras(f.at, f.size, NULL, &e) == PAGELLA_OK && e->xmp == NULL && e->xmp_size == 0U);
    pagella_free(e);
    free(f.at);
}

/* The info says that there are other colours if and only if the extras tell which. */
static void name_colours(chunk first, chunk second, bool are_other) {
    file f = with_chunks(first, second);
    pagella_info info;
    pagella_extras *e = NULL;
    CHECK(pagella_read_info(f.at, f.size, &info) == PAGELLA_OK && info.has_colours == are_other);
    CHECK(pagella_read_extras(f.at, f.size, NULL, &e) == PAGELLA_OK);
    const bool has_numbers = e->gamma != 0U || e->chromaticities[0] != 0U;
    CHECK(((e->primaries != 0U) ? e->primaries != 1U : e->srgb == PAGELLA_NOT_SAID && has_numbers) == are_other);
    pagella_free(e);
    free(f.at);
}

static void name_all_colours(void) {
    static const char white[33] = "\0\0\1";
    const chunk p3 = {"cICP", "\x0C\x0D\0\1", 4};
    const chunk srgb = {"cICP", "\1\x0D\0\1", 4};
    const chunk gamma = {"gAMA", "\0\0\xB1\x8F", 4};
    name_colours(p3, srgb, true);
    name_colours(srgb, p3, false);
    name_colours(gamma, (chunk){"sRGB", "", 1}, false);
    name_colours(gamma, (chunk){"sRGB", "\4", 1}, true);
    name_colours(gamma, (chunk){"sRGB", "", 0}, true);
    name_colours(gamma, (chunk){"cICP", "\1\x0D\1\1", 4}, true);
    name_colours(gamma, (chunk){"cICP", "\1\x0D\0\2", 4}, true);
    name_colours(gamma, (chunk){"cICP", "\1\0\0\1", 4}, true);
    name_colours((chunk){"gAMA", "\0\0\0", 4}, (chunk){"gAMA", "\0\0\1", 3}, false);
    name_colours((chunk){"gAMA", "\x80\0\0", 4}, (chunk){"cHRM", white, 31}, false);
    name_colours((chunk){"cHRM", white, 32}, (chunk){0}, true);
    name_colours((chunk){"cHRM", white + 4, 28}, (chunk){"iDOT", "", 0}, false);
}

typedef enum place {
    NOTHING,
    COLOURS, /* the checksum of their chunk */
    PIXELS, /* the same */
    STREAM, /* the one at its own end */
} place;

/* Two rows of one pixel, 0 and 1, from size bytes, behind a list of colours. One bit of a chunk may be wrong. */
static void read_faulty(uint8_t bits, pag_kind kind, chunk colours, size_t size, place wrong, pagella_status status) {
    static const uint8_t raw[7] = {0, 0, 0, 1, 0, 2, 0};
    file f = begin(1, 2, bits, kind);
    if (colours.name != NULL) {
        add(&f, colours.name, colours.data, colours.size);
        f.at[f.size - 1U] ^= (wrong == COLOURS) ? 1U : 0U;
    }
    add_stored(&f, "IDAT", NULL, 0, raw, size);
    const size_t end = f.size;
    if (wrong == STREAM) {
        f.at[end - 5U] ^= 1U;
        const size_t length = 11U + size;
        (void)pag_end_chunk(f.at + end - length - 12U, "IDAT", length);
    }
    f.at[end - 1U] ^= (wrong == PIXELS) ? 1U : 0U;
    add(&f, "IEND", NULL, 0);
    for (uint32_t threads = 1; threads < 5U; threads += 3U) {
        uint8_t pixels[8] = {0};
        CHECK(pagella_read(f.at, f.size, &(pagella_options){.threads = threads}, PAGELLA_RGBA, pixels, 4) == status);
        CHECK(status != PAGELLA_OK || (kind == PAG_GREY && pixels[0] == 0U && pixels[4] == 1U) ||
              (kind == PAG_INDEXED && memcmp(pixels, "abc\377", 4) == 0));
    }
    free(f.at);
}

/* What libpng only warns of is forgiven, and what may have cost pixels is not. */
static void forgive(void) {
    const chunk none = {0};
    const chunk two = {"PLTE", "abcdef", 6};
    read_faulty(8, PAG_GREY, none, 4, NOTHING, PAGELLA_OK);
    read_faulty(8, PAG_GREY, two, 4, NOTHING, PAGELLA_OK);
    read_faulty(8, PAG_GREY, two, 4, COLOURS, PAGELLA_OK);
    read_faulty(8, PAG_GREY, (chunk){"PLTE", "abcd", 4}, 4, NOTHING, PAGELLA_OK);
    read_faulty(8, PAG_GREY, (chunk){"PLTE", "", 0}, 4, NOTHING, PAGELLA_OK);
    read_faulty(1, PAG_INDEXED, (chunk){"PLTE", "abcdefghi", 9}, 4, NOTHING, PAGELLA_OK);
    read_faulty(1, PAG_INDEXED, two, 4, COLOURS, PAGELLA_DAMAGED);
    read_faulty(1, PAG_INDEXED, (chunk){"PLTE", "abcd", 4}, 4, NOTHING, PAGELLA_DAMAGED);
    for (size_t size = 5; size < 8U; ++size) {
        read_faulty(8, PAG_GREY, none, size, NOTHING, PAGELLA_OK);
        read_faulty(8, PAG_GREY, none, size, PIXELS, PAGELLA_DAMAGED);
    }
    read_faulty(8, PAG_GREY, none, 3, NOTHING, PAGELLA_DAMAGED);
    read_faulty(8, PAG_GREY, none, 4, STREAM, PAGELLA_DAMAGED);
    read_faulty(8, PAG_GREY, none, 4, PIXELS, PAGELLA_DAMAGED);
}

/* With a number it runs only that one of the cases. */
int main(int argc, char **argv) {
    void (*const cases[])(void) = {go_on_behind_the_rows, play_wide,        write_wide, see_through_colours, end_alone,
                                   read_strange_text,     name_all_colours, forgive};
    for (int i = 0; i < (int)(sizeof cases / sizeof *cases); ++i) {
        if (argc < 2 || atoi(argv[1]) == i) {
            cases[i]();
        }
    }
    printf("files made by hand: all as they should be\n");
    return 0;
}
