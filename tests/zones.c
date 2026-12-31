/* zones first count: files of libpng that are large enough for several threads, of many looks, kinds of colour and ways
 * of compression, whole and broken. Several threads have to say what one says, and give the same pixels. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <zlib.h>

#include "check.h"
#include "chunks.h"
#include "pagella.h"
#include "sums.h"

enum {
    BREAKS = 6,
};

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

typedef struct bytes {
    uint8_t *at;
    size_t size, room;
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

static void flush_nothing(png_structp png) {
    (void)png;
}

/* A row of samples: noise on slopes, windows with letters, or blank with a few marks. */
static void draw_row(uint8_t *row, size_t size, uint32_t y, uint32_t look) {
    for (size_t x = 0; x < size; ++x) {
        const uint32_t cell = (uint32_t)(x / 40U) * 31U + y / 12U * 17U;
        const uint32_t letter = (cell * 2654435761U >> ((x / 3U + y % 12U * 5U) % 27U)) & 1U;
        row[x] = (uint8_t)(look == 0U   ? x / 16U + y / 3U + any(12)
                           : look == 1U ? ((cell % 5U < 2U && letter != 0U) ? 30U + cell % 3U : 240U)
                           : look == 2U ? ((any(9000) == 0U) ? any(256) : 255U)
                                        : (y / 200U % 2U != 0U ? any(256) : x / 100U));
    }
}

static bytes write_theirs(uint32_t w, uint32_t h, uint32_t look) {
    static const int kinds[] = {PNG_COLOR_TYPE_RGB, PNG_COLOR_TYPE_RGB_ALPHA, PNG_COLOR_TYPE_GRAY,
                                PNG_COLOR_TYPE_GRAY_ALPHA, PNG_COLOR_TYPE_PALETTE};
    static const int filters[] = {PNG_ALL_FILTERS, PNG_FILTER_PAETH, PNG_FILTER_NONE, PNG_FILTER_UP | PNG_FILTER_SUB};
    const int kind = kinds[any(5)];
    bytes b = {0};
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    if (setjmp(png_jmpbuf(png)) != 0) {
        CHECK(false && "libpng writes");
    }
    png_set_write_fn(png, &b, add_bytes, flush_nothing);
    const uint32_t way = any(12);
    png_set_compression_level(png, way == 0U ? 0 : (int)(1U + any(6)));
    png_set_compression_strategy(png, way == 1U   ? Z_FIXED
                                      : way == 2U ? Z_HUFFMAN_ONLY
                                      : way == 3U ? Z_RLE
                                                  : Z_DEFAULT_STRATEGY);
    png_set_compression_mem_level(png, way == 4U ? 1 : 8);
    png_set_compression_buffer_size(png, any(2) != 0U ? 8192U : any(2) != 0U ? 1U << 24U : 700U);
    const int bits = (kind != PNG_COLOR_TYPE_PALETTE && any(5) == 0U) ? 16 : 8;
    png_set_IHDR(png, info, w, h, bits, kind, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE);
    if (kind == PNG_COLOR_TYPE_PALETTE) {
        png_color set[256];
        for (uint32_t i = 0; i < 256U; ++i) {
            set[i] = (png_color){(uint8_t)i, (uint8_t)(i * 3U), (uint8_t)(255U - i)};
        }
        png_set_PLTE(png, info, set, 256);
    }
    png_write_info(png, info);
    png_set_filter(png, 0, filters[any(4)]);
    const size_t size = png_get_rowbytes(png, info);
    uint8_t *row = malloc(size);
    CHECK(row != NULL);
    for (uint32_t y = 0; y < h; ++y) {
        draw_row(row, size, y, look);
        png_write_row(png, row);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    free(row);
    return b;
}

/* Changes a bit of the pixels' stream, and makes the checksum of its chunk right again. */
static void break_bit(bytes *b) {
    for (;;) {
        const size_t place = any((uint32_t)b->size);
        for (size_t at = PAG_SIGNATURE; b->size - at >= 12U;) {
            const size_t length = pag_number(b->at + at);
            if (memcmp(b->at + at + 4U, "IDAT", 4) == 0 && place >= at + 8U && place < at + 8U + length) {
                b->at[place] ^= (uint8_t)(1U << any(8));
                const uint32_t sum = pag_crc(0, b->at + at + 4U, length + 4U);
                for (uint32_t i = 0; i < 4U; ++i) {
                    b->at[at + 8U + length + i] = (uint8_t)(sum >> (24U - 8U * i));
                }
                return;
            }
            at += length + 12U;
        }
    }
}

static void compare(const bytes *b, pagella_layout layout, bool is_whole) {
    pagella_info info;
    CHECK(pagella_read_info(b->at, b->size, &info) == PAGELLA_OK);
    const size_t size = (size_t)info.width * info.height * 8U;
    const size_t stride = (size_t)info.width * (layout == PAGELLA_RGBA16 ? 8U : layout == PAGELLA_RGB ? 3U : 4U);
    uint8_t *alone = calloc(1, size);
    uint8_t *together = calloc(1, size);
    uint8_t *file = malloc(b->size);
    CHECK(alone != NULL && together != NULL && file != NULL);
    memcpy(file, b->at, b->size);
    const pagella_status one = pagella_read(file, b->size, &(pagella_options){.threads = 1}, layout, alone, stride);
    const uint32_t threads = 3U + any(4);
    const pagella_status more =
        pagella_read(file, b->size, &(pagella_options){.threads = threads}, layout, together, stride);
    CHECK(one == more && (!is_whole || one == PAGELLA_OK));
    CHECK(one != PAGELLA_OK || memcmp(alone, together, size) == 0);
    free(file);
    free(together);
    free(alone);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 40;
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 7U;
        any(2);
        const uint32_t w = 300U + any(any(8) == 0U ? 12000 : 1200);
        const uint32_t h = 1U + (2500000U + any(2000000)) / w / 2U;
        bytes b = write_theirs(w, h, n % 4U);
        pagella_info info;
        CHECK(pagella_read_info(b.at, b.size, &info) == PAGELLA_OK);
        const pagella_layout layout = info.bits == 16U ? PAGELLA_RGBA16 : any(2) != 0U ? PAGELLA_RGB : PAGELLA_BGRA;
        compare(&b, layout, true);
        bytes broken = {.at = malloc(b.size), .size = b.size};
        CHECK(broken.at != NULL);
        for (uint32_t i = 0; i < BREAKS; ++i) {
            memcpy(broken.at, b.at, b.size);
            break_bit(&broken);
            compare(&broken, layout, false);
        }
        broken.size = 100U + any((uint32_t)b.size - 100U);
        if (pagella_read_info(broken.at, broken.size, &info) == PAGELLA_OK) {
            compare(&broken, layout, false);
        }
        free(broken.at);
        free(b.at);
    }
    printf("%u pictures from %u: threads never change what is read\n", count, first);
    return 0;
}
