/* deep first count: writes random pictures of grey and of 16 bits, and reads them back with libpng and with this
 * library. The file has to have no more bits and channels than the pixels need. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "layouts.h"
#include "pagella.h"

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

typedef struct bytes {
    const uint8_t *at;
    size_t left;
} bytes;

static void give_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    CHECK(b->left >= size);
    memcpy(data, b->at, size);
    b->at += size;
    b->left -= size;
}

static void stop_at(png_structp png, png_const_charp text) {
    (void)png;
    (void)fprintf(stderr, "libpng: %s\n", text);
    exit(1);
}

/* As red, green, blue and alpha of 16 bits, in which the 8 of others are the lower ones. */
static uint16_t *read_theirs(const uint8_t *file, size_t size, int *kind, int *bits) {
    bytes b = {file, size};
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, stop_at, stop_at);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL);
    png_set_read_fn(png, &b, give_bytes);
    png_read_info(png, info);
    const uint32_t w = png_get_image_width(png, info);
    const uint32_t h = png_get_image_height(png, info);
    *kind = png_get_color_type(png, info);
    *bits = png_get_bit_depth(png, info);
    png_set_expand(png);
    png_set_gray_to_rgb(png);
    png_set_add_alpha(png, 0xFFFF, PNG_FILLER_AFTER);
    if (is_little()) {
        png_set_swap(png);
    }
    png_read_update_info(png, info);
    const size_t row = png_get_rowbytes(png, info);
    uint16_t *p = malloc((size_t)w * h * 8U);
    uint8_t *line = malloc(row);
    CHECK(p != NULL && line != NULL && row == (size_t)w * (*bits == 16 ? 8U : 4U));
    for (uint32_t y = 0; y < h; ++y) {
        png_read_row(png, line, NULL);
        for (size_t i = 0; i < (size_t)w * 4U; ++i) {
            uint16_t v = line[*bits == 16 ? 0 : i];
            if (*bits == 16) {
                memcpy(&v, line + i * 2U, 2);
            }
            p[(size_t)y * w * 4U + i] = v;
        }
    }
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);
    free(line);
    return p;
}

/* What a picture turns out to be, and with it what its file may be. */
typedef struct truth {
    int is_narrow, is_opaque, is_grey;
} truth;

static uint16_t draw_sample(uint32_t kind, uint32_t x, uint32_t y, uint32_t k, uint32_t colours) {
    switch (kind) {
    case 0:
        return (uint16_t)any(65536);
    case 1: /* slopes with noise */
        return (uint16_t)(x * 90U + y * 50U + k * 3000U + any(200));
    case 2:
        return (uint16_t)((x / 7U + y / 5U * 3U + k) % colours * 40503U);
    default:
        return (uint16_t)(any(9) == 0U ? any(65536) : 1000U);
    }
}

static truth draw(uint8_t *p, size_t stride, uint32_t w, uint32_t h, pagella_layout layout) {
    const look_of_layout *l = &looks[layout];
    const uint32_t kind = any(4);
    const uint32_t colours = 1U + any(any(2) != 0U ? 12 : 400);
    const truth t = {any(3) == 0U || l->bits == 8U, any(2) != 0U, any(3) == 0U || is_grey_layout(layout)};
    truth found = {1, 1, 1};
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint16_t v[4];
            for (uint32_t k = 0; k < 4U; ++k) {
                v[k] = draw_sample(kind, x, y, k, colours);
                v[k] = k < 3U && k > 0U && t.is_grey ? v[0] : k == 3U && t.is_opaque ? 65535U : v[k];
                v[k] = t.is_narrow ? (uint16_t)((v[k] >> 8U) * 257U) : v[k];
            }
            for (uint32_t i = 0; l->order[i] != 0; ++i) {
                const char c = l->order[i];
                const uint16_t s = v[c == 'G' ? 1 : c == 'B' ? 2 : c == 'A' ? 3 : 0];
                found.is_narrow = found.is_narrow && s % 257U == 0U;
                found.is_opaque = found.is_opaque && (c != 'A' || s == 65535U);
                found.is_grey = found.is_grey && (c == 'A' || s == v[0]);
                uint8_t *to = p + y * stride + ((size_t)x * bytes_of(layout) + i * l->bits / 8U);
                if (l->bits == 16U) {
                    memcpy(to, &s, 2);
                } else {
                    *to = (uint8_t)s;
                }
            }
        }
    }
    return found;
}

/* The bytes of a pixel as red, green, blue and alpha, in the bits of the file. */
static void check_against(const uint16_t *theirs, const uint8_t *p, size_t stride, uint32_t w, uint32_t h,
                          pagella_layout layout, uint32_t bits) {
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t *pixel = p + y * stride + (size_t)x * bytes_of(layout);
            CHECK(holds(layout, pixel, theirs + ((size_t)y * w + x) * 4U, bits));
        }
    }
}

static void check_kind(const truth *t, int kind, int bits, int has_profile) {
    CHECK(bits <= (t->is_narrow ? 8 : 16));
    CHECK(kind == PNG_COLOR_TYPE_PALETTE || (kind & PNG_COLOR_MASK_ALPHA) == 0 || !t->is_opaque);
    CHECK(kind == PNG_COLOR_TYPE_PALETTE || (kind & PNG_COLOR_MASK_COLOR) == 0 || !t->is_grey || has_profile);
}

/* Its end is noise, since libpng refuses chunks of profiles that are very short. */
static void make_profile(uint8_t *p, uint32_t size, int is_grey) {
    for (uint32_t i = 0; i < size; ++i) {
        p[i] = (uint8_t)(i < 132U ? 0 : i * i * 2654435761U >> 24U);
    }
    p[3] = (uint8_t)size;
    memcpy(p + 8, "\4\0\0\0mntr", 8);
    memcpy(p + 16, is_grey ? "GRAYXYZ " : "RGB XYZ ", 8);
    memcpy(p + 36, "acsp", 4);
    memcpy(p + 68, "\0\0\xF6\xD6\0\1\0\0\0\0\xD3\x2D", 12);
}

static uint64_t go_through(uint64_t sum) {
    const pagella_layout layout = (pagella_layout)(PAGELLA_GREY + any(LAYOUTS - PAGELLA_GREY));
    const uint32_t most = any(20) == 0U ? 1200 : any(2) != 0U ? 100 : 12;
    const uint32_t w = 1U + any(most);
    const uint32_t h = 1U + any(most);
    const size_t stride = (size_t)w * bytes_of(layout) + any(4);
    uint8_t *p = malloc(stride * h);
    CHECK(p != NULL);
    const truth t = draw(p, stride, w, h, layout);
    const pagella_picture picture = {.pixels = p, .stride = stride, .width = w, .height = h, .layout = layout};
    uint8_t profile[252];
    make_profile(profile, sizeof profile, is_grey_layout(layout));
    const pagella_extras extras = {.icc = profile, .icc_size = any(3) == 0U ? sizeof profile : 0};
    uint8_t *file = NULL;
    uint8_t *other = NULL;
    size_t size = 0;
    size_t other_size = 0;
    pagella_options how = {.threads = 1, .extras = &extras, .is_read_often = any(3) == 0U};
    CHECK(pagella_write(&picture, &how, &file, &size) == PAGELLA_OK);
    how.threads = 2U + any(6);
    CHECK(pagella_write(&picture, &how, &other, &other_size) == PAGELLA_OK);
    CHECK(size == other_size && memcmp(file, other, size) == 0);
    pagella_free(other);
    for (size_t i = 0; i < size; ++i) {
        sum = (sum ^ file[i]) * UINT64_C(0x100000001B3);
    }
    int kind = 0;
    int bits = 0;
    uint16_t *theirs = read_theirs(file, size, &kind, &bits); /* it refuses a profile of the wrong kind */
    check_kind(&t, kind, bits, extras.icc_size != 0U);
    check_against(theirs, p, stride, w, h, layout, bits == 16 ? 16 : 8);
    for (uint32_t i = 0; i < 2U; ++i) {
        const pagella_layout back_layout = i == 0U ? layout : (pagella_layout)any(LAYOUTS);
        const size_t back_stride = (size_t)w * bytes_of(back_layout) + any(4);
        uint8_t *back = malloc(back_stride * h);
        CHECK(back != NULL);
        const pagella_options options = {.threads = 1U + any(5)};
        const pagella_status status = pagella_read(file, size, &options, back_layout, back, back_stride);
        CHECK(status == PAGELLA_OK || (i == 1U && status == PAGELLA_UNSUPPORTED));
        if (status == PAGELLA_OK) {
            check_against(theirs, back, back_stride, w, h, back_layout, bits == 16 ? 16 : 8);
        }
        free(back);
    }
    free(theirs);
    pagella_free(file);
    free(p);
    return sum;
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 500;
    uint64_t sum = UINT64_C(0xCBF29CE484222325);
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 5U;
        any(2);
        sum = go_through(sum);
    }
    printf("%u deep pictures from %u: all the same, sum %016" PRIx64 "\n", count, first, sum);
    return 0;
}
