/* extras first count: profiles, notes and numbers go through a file and come back, also by way of libpng and from it.
 * Damaged and contradictory ones are left out, and never cost any pixels. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "pagella.h"
#include "same.h"
#include "sums.h"

enum {
    WIDTH = 61,
    HEIGHT = 23,
    MOST_NOTE = 40000,
};

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

static void put(uint8_t *p, uint32_t v) {
    for (uint32_t k = 0; k < 4U; ++k) {
        p[k] = (uint8_t)(v >> (24U - 8U * k));
    }
}

/* A profile whose head is sound, and whose one part is not. */
static uint8_t *draw_profile(size_t size, const char *space) {
    uint8_t *p = malloc(size);
    CHECK(p != NULL && size >= 144U);
    for (size_t i = 0; i < size; ++i) {
        p[i] = (uint8_t)((i % 6U < 4U) ? i / 50U : any(256));
    }
    memset(p, 0, 144);
    put(p, (uint32_t)size);
    p[8] = 4;
    memcpy(p + 12, "mntr", 4);
    memcpy(p + 16, space, 4);
    memcpy(p + 20, "XYZ ", 4);
    memcpy(p + 36, "acsp", 4);
    put(p + 68, 0xF6D6);
    put(p + 72, 0x10000);
    put(p + 76, 0xD32D);
    put(p + 128, 1);
    memcpy(p + 132, "desc", 4);
    put(p + 136, 144);
    put(p + 140, (uint32_t)size - 144U);
    return p;
}

static uint8_t *draw_text(size_t size) {
    static const char words[] = "<x:xmpmeta> <rdf:li> </rdf:li> dc:creator tiff:Make 0123456789 ";
    uint8_t *p = malloc(size + 1U);
    CHECK(p != NULL);
    for (size_t i = 0; i < size; ++i) {
        p[i] = (uint8_t)words[(i + any(2)) % (sizeof words - 1U)];
    }
    p[size] = 0;
    return p;
}

/* What libpng takes without a word: it checks some numbers against each other. */
static pagella_extras draw_extras(void) {
    pagella_extras e = {0};
    if (any(2) != 0U) {
        e.icc_size = 200U + 4U * any(any(2) != 0U ? 150 : MOST_NOTE / 4);
        e.icc = draw_profile(e.icc_size, "RGB ");
    } else if (any(2) != 0U) {
        e.srgb = (pagella_srgb)(PAGELLA_SRGB_PERCEPTUAL + any(4));
    }
    if (any(2) != 0U) {
        e.exif_size = 8U + any(MOST_NOTE);
        uint8_t *p = draw_text(e.exif_size);
        memcpy(p, any(2) != 0U ? "II*\0" : "MM\0*", 4);
        e.exif = p;
    }
    if (any(2) != 0U) {
        e.xmp_size = 1U + any(MOST_NOTE);
        e.xmp = draw_text(e.xmp_size);
    }
    if (any(2) != 0U) {
        e.gamma = 45455;
        const uint32_t srgb[8] = {31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000};
        memcpy(e.chromaticities, srgb, sizeof srgb);
    }
    if (any(2) != 0U) {
        e.density_x = 1U + any(100000);
        e.density_y = 1U + any(100000);
        e.is_per_metre = any(2) != 0U;
    }
    if (any(2) != 0U) {
        e.primaries = (uint8_t)(1U + any(12));
        e.transfer = (uint8_t)(1U + any(18));
        e.is_narrow = any(2) != 0U;
        const uint16_t screen[8] = {35400, 14600, 8500, 39850, 6550, 2300, 15635, 16450};
        memcpy(e.screen_chromaticities, screen, sizeof screen);
        e.screen_most = 10000U + any(1U << 26U);
        e.screen_least = 1U + any(100);
    }
    if (any(2) != 0U) {
        e.brightest_pixel = 1U + any(1U << 26U);
        e.brightest_average = 1U + any(1U << 20U);
    }
    return e;
}

static void *unlock(const void *p) {
    void *q;
    memcpy(&q, &p, sizeof q);
    return q;
}

static void free_extras(const pagella_extras *e) {
    free(unlock(e->icc));
    free(unlock(e->exif));
    free(unlock(e->xmp));
}

typedef struct bytes {
    uint8_t *at;
    size_t size, room, read;
} bytes;

static void add_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    if (b->room - b->size < size) {
        b->room = (b->room + size) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    memcpy(b->at + b->size, data, size);
    b->size += size;
}

static void give_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    CHECK(b->size - b->read >= size);
    memcpy(data, b->at + b->read, size);
    b->read += size;
}

static void flush_nothing(png_structp png) {
    (void)png;
}

static void stop_at(png_structp png, png_const_charp text) {
    (void)png;
    (void)fprintf(stderr, "libpng: %s\n", text);
    exit(1);
}

/* When the last bytes of a stream are in a part of the chunk that libpng has not read yet, it takes them for more. */
static void stop_at_warning(png_structp png, png_const_charp text) {
    if (strstr(text, "extra compressed data") == NULL) {
        stop_at(png, text);
    }
}

static uint32_t fixed(png_fixed_point v) {
    return (uint32_t)v;
}

/* Compares what libpng finds in a file. Any complaint of it ends the test. */
static void compare_with_theirs(const uint8_t *file, size_t size, const pagella_extras *e) {
    uint8_t *copy = malloc(size);
    CHECK(copy != NULL);
    memcpy(copy, file, size);
    bytes b = {.at = copy, .size = size};
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, stop_at, stop_at_warning);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    png_set_read_fn(png, &b, give_bytes);
    png_read_png(png, info, PNG_TRANSFORM_IDENTITY, NULL);
    png_charp name;
    png_bytep data;
    png_uint_32 count = 0;
    int way = 0;
    const int has_profile = png_get_iCCP(png, info, &name, &way, &data, &count) != 0;
    CHECK(has_profile == (e->icc_size != 0U) && (!has_profile || is_same_part(e->icc, e->icc_size, data, count)));
    CHECK((png_get_eXIf_1(png, info, &count, &data) != 0) == (e->exif_size != 0U));
    CHECK(e->exif_size == 0U || is_same_part(e->exif, e->exif_size, data, count));
    png_textp text = NULL;
    const int texts = png_get_text(png, info, &text, NULL);
    CHECK(texts == (e->xmp_size != 0U ? 1 : 0));
    if (texts == 1) {
        CHECK(strcmp(text->key, "XML:com.adobe.xmp") == 0 && text->compression == PNG_ITXT_COMPRESSION_NONE);
        CHECK(text->itxt_length == e->xmp_size && memcmp(text->text, e->xmp, e->xmp_size) == 0);
    }
    /* libpng before 1.6.47 tells of numbers that a profile or a mark only implies. */
    const int is_implied = png_access_version_number() < 10647U && (has_profile || e->srgb != PAGELLA_NOT_SAID);
    png_fixed_point g = 0;
    CHECK(is_implied || ((png_get_gAMA_fixed(png, info, &g) != 0) == (e->gamma != 0U) && fixed(g) == e->gamma));
    png_fixed_point c[8] = {0};
    CHECK(is_implied || (png_get_cHRM_fixed(png, info, &c[0], &c[1], &c[2], &c[3], &c[4], &c[5], &c[6], &c[7]) != 0) ==
                            (e->chromaticities[0] != 0U));
    for (int i = 0; i < 8; ++i) {
        CHECK(is_implied || fixed(c[i]) == e->chromaticities[i]);
    }
    int intent = -1;
    CHECK((png_get_sRGB(png, info, &intent) != 0) == (e->srgb != PAGELLA_NOT_SAID));
    CHECK(intent + 1 == (int)e->srgb);
    png_uint_32 x = 0;
    png_uint_32 y = 0;
    int unit = 0;
    (void)png_get_pHYs(png, info, &x, &y, &unit);
    CHECK(x == e->density_x && y == e->density_y && (unit != 0) == e->is_per_metre);
#ifdef PNG_cICP_SUPPORTED
    png_byte say[4] = {0, 0, 0, 1};
    CHECK((png_get_cICP(png, info, &say[0], &say[1], &say[2], &say[3]) != 0) == (e->primaries != 0U));
    CHECK(say[0] == e->primaries && say[1] == e->transfer && say[2] == 0 && (say[3] == 0) == e->is_narrow);
#endif
#ifdef PNG_cLLI_SUPPORTED
    png_uint_32 most = 0;
    png_uint_32 average = 0;
    (void)png_get_cLLI_fixed(png, info, &most, &average);
    CHECK(most == e->brightest_pixel && average == e->brightest_average);
#endif
#ifdef PNG_mDCV_SUPPORTED
    png_fixed_point s[8] = {0};
    png_uint_32 light[2] = {0};
    (void)png_get_mDCV_fixed(png, info, &s[6], &s[7], &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &light[0], &light[1]);
    for (int i = 0; i < 8; ++i) {
        CHECK(fixed(s[i]) == e->screen_chromaticities[i] * 2U);
    }
    CHECK(light[0] == e->screen_most && light[1] == e->screen_least);
#endif
    png_destroy_read_struct(&png, &info, NULL);
    free(copy);
}

/* A file of libpng that says the same, with some of it behind the pixels and the text compressed. */
static bytes write_theirs(const uint8_t *pixels, const pagella_extras *e) {
    bytes b = {0};
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, stop_at, stop_at);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    png_set_write_fn(png, &b, add_bytes, flush_nothing);
    png_set_IHDR(png, info, WIDTH, HEIGHT, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE, 0, 0);
    if (e->icc_size != 0U) {
        png_set_iCCP(png, info, "a name", 0, e->icc, (png_uint_32)e->icc_size);
    }
    if (e->srgb != PAGELLA_NOT_SAID) {
        png_set_sRGB(png, info, (int)e->srgb - 1);
    }
    if (e->gamma != 0U) {
        png_set_gAMA_fixed(png, info, (png_fixed_point)e->gamma);
    }
    if (e->exif_size != 0U) {
        png_set_eXIf_1(png, info, (png_uint_32)e->exif_size, unlock(e->exif));
    }
    if (e->density_x != 0U) {
        png_set_pHYs(png, info, e->density_x, e->density_y, e->is_per_metre ? 1 : 0);
    }
    png_write_info(png, info);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        png_write_row(png, pixels + (size_t)y * WIDTH * 3U);
    }
    if (e->xmp_size != 0U) {
        char key[] = "XML:com.adobe.xmp";
        char tag[] = "x-default";
        char other[] = "a name";
        const png_text text = {
            .compression = any(2) != 0U ? PNG_ITXT_COMPRESSION_zTXt : PNG_ITXT_COMPRESSION_NONE,
            .key = key,
            .text = unlock(e->xmp),
            .itxt_length = e->xmp_size,
            .lang = tag,
            .lang_key = other,
        };
        png_set_text(png, info, &text, 1);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    return b;
}

static void draw(uint8_t *p) {
    const uint32_t colours = 1U + any(any(2) != 0U ? 30 : 300);
    const uint32_t is_grey = any(2);
    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
        const uint32_t v = any(colours);
        p[i * 3U] = (uint8_t)v;
        p[i * 3U + 1U] = (uint8_t)(is_grey != 0U ? v : v * 7U);
        p[i * 3U + 2U] = (uint8_t)(is_grey != 0U ? v : v >> 8U);
    }
}

static void go_through(void) {
    static uint8_t pixels[WIDTH * HEIGHT * 3];
    draw(pixels);
    const pagella_extras e = draw_extras();
    const pagella_picture picture = {.pixels = pixels, .stride = WIDTH * 3, .width = WIDTH, .height = HEIGHT};
    const pagella_options options = {.extras = &e};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(pagella_write(&picture, &options, &file, &size) == PAGELLA_OK);
    if (getenv("KEEP") != NULL) {
        FILE *f = fopen(getenv("KEEP"), "wb");
        CHECK(f != NULL && fwrite(file, 1, size, f) == size && fclose(f) == 0);
    }
    compare_with_theirs(file, size, &e);
    pagella_extras *back = NULL;
    CHECK(pagella_read_extras(file, size, NULL, &back) == PAGELLA_OK && is_same(&e, back));
    pagella_free(back);
    uint8_t *again = NULL;
    pagella_info info;
    CHECK(pagella_read_new(file, size, NULL, PAGELLA_RGB, &again, &info) == PAGELLA_OK);
    CHECK(memcmp(again, pixels, sizeof pixels) == 0);
    const int is_srgb = e.primaries != 0U ? e.primaries == 1U && e.transfer == 13U && !e.is_narrow
                                          : e.icc_size == 0U && (e.srgb != PAGELLA_NOT_SAID || e.gamma == 0U);
    CHECK(info.has_colours == !is_srgb);
    pagella_free(again);
    pagella_free(file);

    pagella_extras some = {.icc = e.icc, .icc_size = e.icc_size, .srgb = e.srgb, .gamma = e.gamma};
    some.exif = e.exif, some.exif_size = e.exif_size, some.xmp = e.xmp, some.xmp_size = e.xmp_size;
    some.density_x = e.density_x, some.density_y = e.density_y, some.is_per_metre = e.is_per_metre;
    bytes b = write_theirs(pixels, &some);
    CHECK(pagella_read_extras(b.at, b.size, NULL, &back) == PAGELLA_OK && is_same(&some, back));
    pagella_free(back);
    free(b.at);
    free_extras(&e);
}

static pagella_status write_with(const pagella_extras *e, uint8_t **file, size_t *size) {
    static const uint8_t pixels[12];
    const pagella_picture picture = {.pixels = pixels, .stride = 6, .width = 2, .height = 2};
    return pagella_write(&picture, &(pagella_options){.extras = e}, file, size);
}

static void refuse(void) {
    uint8_t *file = NULL;
    size_t size = 0;
    uint8_t *icc = draw_profile(500, "RGB ");
    const uint8_t text[] = "II*\0 text";
    const pagella_extras wrong[] = {
        {.icc = icc, .icc_size = 499},
        {.icc_size = 500},
        {.exif = text + 1, .exif_size = 8},
        {.exif = text, .exif_size = 3},
        {.exif_size = 8},
        {.xmp = text, .xmp_size = 9}, /* there is a zero in it */
        {.xmp_size = 1},
        {.primaries = 9},
        {.transfer = 9},
        {.is_narrow = true},
        {.srgb = (pagella_srgb)5},
        {.gamma = 0x80000000U},
        {.density_x = 0xFFFFFFFFU},
        {.chromaticities = {[7] = 0x80000000U}},
        {.screen_most = 7},
        {.brightest_average = 0x80000000U},
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        CHECK(write_with(&wrong[i], &file, &size) == PAGELLA_BAD_ARGUMENT && file == NULL);
    }
    uint8_t *other = draw_profile(500, "CMYK");
    CHECK(write_with(&(pagella_extras){.icc = other, .icc_size = 500}, &file, &size) == PAGELLA_BAD_ARGUMENT);
    free(other);
    free(icc);
}

/* A zlib stream of one stored block is all that a chunk needs here. */
static size_t add_chunk(uint8_t *to, const char *name, const uint8_t *data, size_t size) {
    put(to, (uint32_t)size);
    memcpy(to + 4, name, 4);
    memcpy(to + 8, data, size);
    put(to + 8 + size, pag_crc(0, to + 4, size + 4U));
    return size + 12U;
}

/* Puts chunks behind the first one of a small file, and reads what the file says then. */
static pagella_extras *read_with(const uint8_t *chunks, size_t count, size_t memory, pagella_status wanted) {
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(write_with(NULL, &file, &size) == PAGELLA_OK);
    uint8_t *more = malloc(size + count);
    CHECK(more != NULL);
    memcpy(more, file, 33);
    memcpy(more + 33, chunks, count);
    memcpy(more + 33 + count, file + 33, size - 33U);
    pagella_extras *e = NULL;
    CHECK(pagella_read_extras(more, size + count, &(pagella_options){.memory = memory}, &e) == wanted);
    uint8_t *pixels = NULL;
    CHECK(pagella_read_new(more, size + count, NULL, PAGELLA_RGB, &pixels, NULL) == PAGELLA_OK);
    pagella_free(pixels);
    pagella_free(file);
    free(more);
    return e;
}

static void leave_out(void) {
    static uint8_t chunks[4096];
    size_t n = add_chunk(chunks, "gAMA", (const uint8_t *)"\0\0\xB1\x8F", 4);
    n += add_chunk(chunks + n, "gAMA", (const uint8_t *)"\0\0\1\1", 4); /* the first one stays */
    n += add_chunk(chunks + n, "sRGB", (const uint8_t *)"\4", 1);
    n += add_chunk(chunks + n, "cICP", (const uint8_t *)"\11\20\1\1", 4); /* not for red, green and blue */
    n += add_chunk(chunks + n, "pHYs", (const uint8_t *)"\0\0\0\1\0\0\0\1\2", 9);
    n += add_chunk(chunks + n, "eXIf", (const uint8_t *)"Exif\0\0II*", 10);
    n += add_chunk(chunks + n, "iCCP", (const uint8_t *)"name\0\0\x78\1 no profile", 19);
    n += add_chunk(chunks + n, "cLLI", (const uint8_t *)"\0\0\0\1\0\0\0", 7);
    uint8_t screen[24] = {1, 2, 3};
    n += add_chunk(chunks + n, "mDCV", screen, sizeof screen); /* needs cICP */
    n += add_chunk(chunks + n, "iTXt", (const uint8_t *)"XML:com.adobe.xmp\0\0\0\0", 21); /* no end of a name */
    n += add_chunk(chunks + n, "iTXt", (const uint8_t *)"XML:com.adobe.xmp\0\1\0\0\0 no stream", 31);
    pagella_extras *e = read_with(chunks, n, 0, PAGELLA_OK);
    CHECK(is_same(&(pagella_extras){.gamma = 45455}, e));
    pagella_free(e);
}

/* Limits of memory count, for what is packed as for what is not. */
static void keep_limits(void) {
    enum { LONG = 3000000 };
    uint8_t *spaces = malloc(LONG + 1);
    CHECK(spaces != NULL);
    memset(spaces, ' ', LONG);
    spaces[LONG] = 0;
    uint8_t *icc = draw_profile(300000, "RGB ");
    const pagella_extras given[] = {{.icc = icc, .icc_size = 300000}, {.xmp = spaces, .xmp_size = LONG}};
    for (int i = 0; i < 2; ++i) {
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(write_with(&given[i], &file, &size) == PAGELLA_OK);
        pagella_extras *e = NULL;
        CHECK(pagella_read_extras(file, size, &(pagella_options){.memory = 299999}, &e) == PAGELLA_TOO_LARGE);
        CHECK(e == NULL);
        CHECK(pagella_read_extras(file, size, &(pagella_options){.memory = LONG + 1000}, &e) == PAGELLA_OK);
        CHECK(is_same(&given[i], e));
        pagella_free(e);
        pagella_free(file);
    }
    free(icc);
    /* Text that grows a thousand times. */
    static uint8_t pixels[WIDTH * HEIGHT * 3];
    state = 1;
    for (int i = 0; i < 4; ++i) {
        bytes b = write_theirs(pixels, &(pagella_extras){.xmp = spaces, .xmp_size = LONG});
        pagella_extras *e = NULL;
        CHECK(pagella_read_extras(b.at, b.size, &(pagella_options){.memory = 2900000}, &e) == PAGELLA_TOO_LARGE);
        free(b.at);
    }
    free(spaces);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 500;
    refuse();
    leave_out();
    keep_limits();
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 7U;
        any(2);
        go_through();
    }
    printf("extras of %u pictures from %u: all came back\n", count, first);
    return 0;
}
