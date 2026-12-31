/* kinds first count [folder]: libpng writes random pictures of all kinds of colour, depth and filter, with and without
 * interlacing, and this library has to read the same pixels as libpng, in a layout and a stride of its choice. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "layouts.h"
#include "pagella.h"
#include "rows_sink.h"
#include "sums.h"

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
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
    if (b->size - b->read < size) {
        png_error(png, "end");
    }
    memcpy(data, b->at + b->read, size);
    b->read += size;
}

/* It has something to say about filters that small pictures cannot have. */
static void say_nothing(png_structp png, png_const_charp text) {
    (void)png;
    (void)text;
}

static void flush_nothing(png_structp png) {
    (void)png;
}

static bytes write_theirs(uint32_t w, uint32_t h) {
    static const int kinds[] = {PNG_COLOR_TYPE_GRAY, PNG_COLOR_TYPE_PALETTE, PNG_COLOR_TYPE_RGB,
                                PNG_COLOR_TYPE_GRAY_ALPHA, PNG_COLOR_TYPE_RGB_ALPHA};
    const int kind = kinds[any(5)];
    const int is_small = kind == PNG_COLOR_TYPE_GRAY || kind == PNG_COLOR_TYPE_PALETTE;
    volatile int bits = is_small ? 1 << any(kind == PNG_COLOR_TYPE_GRAY ? 5 : 4) : 8 << any(2);
    bits = any(2) == 0U ? 8 : bits;
    bytes b = {0};
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, say_nothing);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    if (setjmp(png_jmpbuf(png)) != 0) {
        CHECK(false && "libpng writes");
    }
    png_set_write_fn(png, &b, add_bytes, flush_nothing);
    png_set_compression_level(png, (int)any(10));
    png_set_compression_mem_level(png, (int)(1U + any(9))); /* small ones make many blocks */
    png_set_compression_strategy(png, (int)any(5));
    png_set_compression_buffer_size(png, 6 + any(any(2) != 0U ? 100 : 100000));
    png_set_IHDR(png, info, w, h, bits, kind, any(3) == 0U ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE);
    const uint32_t colours = 1U << bits;
    if (kind == PNG_COLOR_TYPE_PALETTE) {
        png_color set[256];
        uint8_t alpha[256];
        const uint32_t is_grey = any(2);
        for (uint32_t i = 0; i < colours; ++i) {
            set[i] = (png_color){(uint8_t)any(256), (uint8_t)any(256), (uint8_t)any(256)};
            set[i] = is_grey != 0U ? (png_color){set[i].red, set[i].red, set[i].red} : set[i];
            alpha[i] = (uint8_t)any(256);
        }
        png_set_PLTE(png, info, set, (int)colours);
        if (any(2) == 0U) {
            png_set_tRNS(png, info, alpha, (int)(1U + any(colours)), NULL);
        }
    } else if ((kind & PNG_COLOR_MASK_ALPHA) == 0 && any(2) == 0U) {
        const png_color_16 key = {.red = 1, .green = 1, .blue = 1, .gray = 1};
        png_set_tRNS(png, info, NULL, 0, &key);
    }
    png_write_info(png, info);
    const size_t row = png_get_rowbytes(png, info);
    uint8_t *p = malloc(row * h);
    uint8_t **rows = malloc(h * sizeof *rows);
    CHECK(p != NULL && rows != NULL);
    const uint32_t look = any(4);
    for (size_t i = 0; i < row * h; ++i) {
        const size_t x = i % row;
        const size_t y = i / row;
        p[i] = (uint8_t)(look == 0U   ? any(256)
                         : look == 1U ? x / 3U + y * 2U + any(3)
                         : look == 2U ? (any(9) == 0U ? any(256) : (y > 0U ? p[i - row] : 1U))
                                      : (x / 30U + y / 7U) % 5U);
        p[i] = (look == 3U && bits == 16 && x % 2U == 0U) ? 0 : p[i];
    }
    for (uint32_t y = 0; y < h; ++y) {
        rows[y] = p + y * row;
    }
    const uint32_t filters = any(3);
    static const int each[] = {PNG_FILTER_NONE, PNG_FILTER_SUB, PNG_FILTER_UP, PNG_FILTER_AVG, PNG_FILTER_PAETH};
    if (filters == 0U) {
        png_set_filter(png, 0, PNG_ALL_FILTERS);
        png_write_image(png, rows);
    } else {
        const int passes = png_set_interlace_handling(png);
        png_set_filter(png, 0, PNG_ALL_FILTERS);
        for (int pass = 0; pass < passes; ++pass) {
            for (uint32_t y = 0; y < h; ++y) {
                if (filters == 2U || y % 16U == 0U) {
                    png_set_filter(png, 0, each[any(5)]);
                }
                png_write_row(png, rows[y]);
            }
        }
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    free(rows);
    free(p);
    return b;
}

/* Bits of a transparent colour above those of a sample mean nothing, whatever they are. */
static void spoil_key(bytes *b) {
    const uint32_t bits = b->at[24];
    const uint32_t kind = b->at[25];
    for (size_t at = 8; bits < 16U && kind != PNG_COLOR_TYPE_PALETTE && memcmp(b->at + at + 4U, "IDAT", 4) != 0;) {
        const size_t length = (size_t)b->at[at + 2U] << 8U | b->at[at + 3U];
        if (memcmp(b->at + at + 4U, "tRNS", 4) == 0) {
            for (size_t i = 0; i < length; i += 2U) {
                b->at[at + 8U + i] = 0xA5;
            }
            const uint32_t sum = pag_crc(0, b->at + at + 4U, length + 4U);
            for (uint32_t k = 0; k < 4U; ++k) {
                b->at[at + 8U + length + k] = (uint8_t)(sum >> (24U - 8U * k));
            }
        }
        at += length + 12U;
    }
}

/* As red, green, blue and alpha, with as many bits as the file has, but at least 8. */
static uint8_t *read_theirs(bytes *b, uint32_t w, uint32_t h, int is_wide) {
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, say_nothing);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    if (setjmp(png_jmpbuf(png)) != 0) {
        CHECK(false && "libpng reads");
    }
    png_set_read_fn(png, b, give_bytes);
    png_read_info(png, info);
    png_set_expand(png);
    png_set_gray_to_rgb(png);
    png_set_add_alpha(png, 0xFFFF, PNG_FILLER_AFTER);
    const uint16_t one = 1;
    if (is_wide && *(const uint8_t *)&one == 1U) { /* the machine has the lowest byte first */
        png_set_swap(png);
    }
    (void)png_set_interlace_handling(png);
    png_read_update_info(png, info);
    const size_t row = png_get_rowbytes(png, info);
    CHECK(row == (size_t)w * (is_wide ? 8U : 4U));
    uint8_t *p = malloc(row * h);
    uint8_t **rows = malloc(h * sizeof *rows);
    CHECK(p != NULL && rows != NULL);
    for (uint32_t y = 0; y < h; ++y) {
        rows[y] = p + y * row;
    }
    png_read_image(png, rows);
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);
    free(rows);
    return p;
}

static void compare(const bytes *b, const uint8_t *theirs, const pagella_info *info) {
    const uint32_t w = info->width;
    const uint32_t bits = info->bits == 16U ? 16 : 8;
    const pagella_layout layout = (pagella_layout)any(LAYOUTS);
    const uint32_t size = bytes_of(layout);
    const size_t stride = (size_t)w * size + (any(2) != 0U ? 0U : any(9));
    uint8_t *mine = malloc(stride * (info->height - 1U) + (size_t)w * size);
    uint8_t *file = malloc(b->size);
    CHECK(mine != NULL && file != NULL);
    memcpy(file, b->at, b->size);
    const pagella_status status = pagella_read(file, b->size, NULL, layout, mine, stride);
    const int fits = looks[layout].bits >= bits && (info->is_grey || !is_grey_layout(layout));
    CHECK(status == (fits ? PAGELLA_OK : PAGELLA_UNSUPPORTED));
    for (uint32_t y = 0; y < info->height && (fits || info->is_grey); ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (size_t)y * w + x;
            uint16_t rgba[4] = {theirs[i * 4U], theirs[i * 4U + 1U], theirs[i * 4U + 2U], theirs[i * 4U + 3U]};
            if (bits == 16U) {
                memcpy(rgba, theirs + i * 8U, 8);
            }
            CHECK(!info->is_grey || (rgba[0] == rgba[1] && rgba[0] == rgba[2]));
            CHECK(!fits || holds(layout, mine + y * stride + (size_t)x * size, rgba, bits));
        }
    }
    check_rows(file, b->size, NULL, layout, status, mine, stride);
    free(file);
    free(mine);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 1000;
    for (uint32_t s = first; s < first + count; ++s) {
        state = s * UINT64_C(0x9E3779B97F4A7C15) + 1U;
        any(2);
        const uint32_t most = any(30) == 0U ? 1500 : any(6) == 0U ? 300 : any(2) != 0U ? 60 : 12;
        const uint32_t w = 1U + any(most);
        const uint32_t h = 1U + any(most);
        bytes b = write_theirs(w, h);
        if (s % 3U == 0U) {
            spoil_key(&b);
        }
        pagella_info info;
        if (pagella_read_info(b.at, b.size, &info) != PAGELLA_OK || info.width != w || info.height != h) {
            printf("picture %u: no sound head\n", s);
            return 1;
        }
        uint8_t *theirs = read_theirs(&b, w, h, info.bits == 16U);
        compare(&b, theirs, &info);
        if (argc > 3) { /* for the fuzzer */
            char path[4096];
            (void)snprintf(path, sizeof path, "%s/kind-%u.png", argv[3], s);
            FILE *f = fopen(path, "wb");
            CHECK(f != NULL && fwrite(b.at, 1, b.size, f) == b.size && fclose(f) == 0);
        }
        free(theirs);
        free(b.at);
    }
    printf("%u pictures from %u of all kinds: all the same\n", count, first);
    return 0;
}
