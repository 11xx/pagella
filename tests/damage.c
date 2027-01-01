/* damage first count: breaks files of two writers in many ways and reads them, with exact memory behind the file and the
 * pixels, so that the sanitizers see any step outside. Whole files behind a limit of memory are read too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "layouts.h"
#include "pagella.h"
#include "play.h"
#include "rows_sink.h"
#include "same.h"
#include "sums.h"

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

static void draw(uint8_t *p, uint32_t w, uint32_t h) {
    const uint32_t kind = any(5);
    const uint32_t colours = 1U + any(any(2) != 0U ? 20 : 300);
    for (uint32_t i = 0; i < w * h; ++i) {
        const uint32_t x = i % w;
        const uint32_t y = i / w;
        uint32_t v = any(colours) * 2654435761U;
        if (kind == 0U) {
            v = (x / 5U + y / 7U * 3U) % colours * 2654435761U;
        } else if (kind == 1U) {
            v = (x * 3U + any(4)) << 16U | (y * 2U + any(3)) << 8U | (x + y);
        } else if (kind == 2U && any(12) != 0U) {
            v = 0x203040U;
        } else if (kind == 3U && y > 9U) {
            memcpy(p + (size_t)i * 4U, p + (size_t)(i - 9U * w) * 4U, 4);
            continue;
        }
        const uint8_t made[4] = {(uint8_t)(v >> 16U), (uint8_t)(v >> 8U), (uint8_t)v,
                                 any(9) != 0U ? 255 : (uint8_t)(v >> 24U)};
        memcpy(p + (size_t)i * 4U, made, 4);
    }
}

static void read_once(const uint8_t *file, size_t size, size_t memory) {
    uint8_t *exact = malloc(size != 0U ? size : 1U);
    CHECK(exact != NULL);
    memcpy(exact, file, size);
    pagella_info info;
    const pagella_status status = pagella_read_info(exact, size, &info);
    if (status == PAGELLA_OK && (uint64_t)info.width * info.height < 1U << 22U) {
        const pagella_options options = {.memory = memory};
        const pagella_layout layout = (pagella_layout)any(LAYOUTS);
        uint8_t *pixels = NULL;
        const pagella_status read = pagella_read_new(exact, size, &options, layout, &pixels, NULL);
        CHECK((read == PAGELLA_OK) == (pixels != NULL));
        const int fits = info.bits <= looks[layout].bits && (info.is_grey || !is_grey_layout(layout));
        CHECK(fits || read != PAGELLA_OK);
        if (memory == 0U) {
            check_rows(exact, size, &options, layout, read, pixels, (size_t)info.width * bytes_of(layout));
        }
        pagella_free(pixels);
        check_extras(exact, size, &options);
        check_playing(exact, size, &options);
    }
    free(exact);
}

/* Makes the checksums of all chunks right again, so that what they hold is read. */
static void mend(uint8_t *file, size_t size) {
    for (size_t at = 8; size - at >= 12U;) {
        const size_t length =
            (size_t)file[at] << 24U | (size_t)file[at + 1U] << 16U | (size_t)file[at + 2U] << 8U | file[at + 3U];
        if (length > size - at - 12U) {
            return;
        }
        const uint32_t sum = pag_crc(0, file + at + 4U, length + 4U);
        for (uint32_t k = 0; k < 4U; ++k) {
            file[at + 8U + length + k] = (uint8_t)(sum >> (24U - 8U * k));
        }
        at += length + 12U;
    }
}

/* Some that take few bytes, so that damage finds them. */
static pagella_extras some_extras(uint8_t profile[200]) {
    static const uint8_t note[] = "MM\0*a note";
    pagella_extras e = {.gamma = 1U + any(3), .density_x = any(2), .is_per_metre = any(2) != 0U};
    memset(profile, 0, 200);
    profile[3] = 200;
    memcpy(profile + 16, "RGB ", 4);
    memcpy(profile + 36, "acsp", 4);
    e.icc = profile;
    e.icc_size = any(2) != 0U ? 200 : 0;
    e.exif = note;
    e.exif_size = any(2) != 0U ? sizeof note : 0;
    e.xmp = note + 4;
    e.xmp_size = any(2) != 0U ? 6 : 0;
    e.primaries = (uint8_t)any(3);
    e.transfer = e.primaries;
    e.screen_most = e.primaries;
    e.srgb = (pagella_srgb)any(5);
    e.gamma = (e.srgb != PAGELLA_NOT_SAID) ? 45455U : e.gamma; /* what sRGB has */
    return e;
}

/* What libpng makes of a picture. */
static uint8_t *write_theirs(const uint8_t *p, uint32_t w, uint32_t h, size_t *size) {
    static const uint32_t formats[] = {PNG_FORMAT_RGBA, PNG_FORMAT_LINEAR_RGB_ALPHA, PNG_FORMAT_LINEAR_Y};
    const uint32_t format = w >= 2U && any(4) == 0U ? formats[1U + any(2)] : formats[0];
    const uint32_t narrower = format == PNG_FORMAT_RGBA ? 1U : 2U; /* the same bytes make fewer pixels of 16 bits */
    png_image image = {.version = PNG_IMAGE_VERSION, .width = w / narrower, .height = h, .format = format};
    png_alloc_size_t bytes = PNG_IMAGE_PNG_SIZE_MAX(image);
    uint8_t *file = malloc(bytes);
    CHECK(file != NULL && png_image_write_to_memory(&image, file, &bytes, 0, p, 0, NULL) != 0);
    *size = bytes;
    return file;
}

/* The picture, and then some of it again somewhere else. */
static uint8_t *write_moving(uint8_t *p, uint32_t w, uint32_t h, size_t *size) {
    const pagella_picture picture = {
        .pixels = p, .stride = (size_t)w * 4U, .width = w, .height = h, .layout = PAGELLA_RGBA};
    pagella_animation_writer *writer = NULL;
    uint8_t *file = NULL;
    CHECK(pagella_animation_writer_open(&(pagella_animation){w, h, any(3)}, NULL, &writer) == PAGELLA_OK);
    for (uint32_t i = 0; i < 4U; ++i) {
        CHECK(pagella_animation_writer_add(writer, &picture, any(2) != 0U ? 40U : 70001U) == PAGELLA_OK);
        const uint32_t from = any(w * h);
        memmove(p, p + (size_t)from * 4U, (size_t)(w * h - from) * 4U);
    }
    CHECK(pagella_animation_writer_finish(writer, &file, size) == PAGELLA_OK);
    pagella_animation_writer_close(writer);
    return file;
}

static void break_file(const uint8_t *file, size_t size) {
    uint8_t *broken = malloc(size + 64U);
    CHECK(broken != NULL);
    for (int round = 0; round < 24; ++round) {
        memcpy(broken, file, size);
        size_t length = size;
        const uint32_t early =
            any(3) != 0U && size > 240U ? 80U + 160U * any(2) : (uint32_t)size; /* most is decided at the start */
        for (uint32_t n = 1U + any(4); n > 0U; --n) {
            const uint32_t at = any(5) == 0U ? any((uint32_t)size) : 20U + any(early - 20U);
            switch (any(4)) {
            case 0:
                broken[at] ^= (uint8_t)(1U << any(8));
                break;
            case 1:
                broken[at] = (uint8_t)any(256);
                break;
            case 2:
                broken[at] = any(2) != 0U ? 255 : 0;
                break;
            default:
                length = (at < length) ? at : length;
                break;
            }
        }
        if (any(8) != 0U && length > 20U) {
            mend(broken, length);
        }
        read_once(broken, length, any(4) == 0U ? 1000U + any(200000) : 0U);
    }
    free(broken);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 500;
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 99U;
        const uint32_t w = 1U + any(any(3) == 0U ? 400 : 40);
        const uint32_t h = 1U + any(any(3) == 0U ? 200 : 40);
        uint8_t *p = malloc((size_t)w * h * 4U);
        CHECK(p != NULL);
        draw(p, w, h);
        const pagella_picture picture = {
            .pixels = p, .stride = (size_t)w * 4U, .width = w, .height = h, .layout = PAGELLA_RGBA};
        uint8_t *file = NULL;
        size_t size = 0;
        uint8_t profile[200];
        const pagella_extras extras = some_extras(profile);
        const pagella_options options = {.extras = any(2) != 0U ? &extras : NULL};
        CHECK(pagella_write(&picture, &options, &file, &size) == PAGELLA_OK);
        break_file(file, size);
        pagella_free(file);

        size = 0;
        file = write_theirs(p, w, h, &size);
        break_file(file, size);
        free(file);

        file = write_moving(p, w, h, &size);
        break_file(file, size);
        pagella_free(file);
        free(p);
    }
    printf("%u pictures from %u broken: nothing went outside\n", count, first);
    return 0;
}
