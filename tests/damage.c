/* damage first count: breaks files of two writers in many ways and reads them, with exact memory behind the file and the
 * pixels, so that the sanitizers see any step outside. Whole files behind a limit of memory are read too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "pngtrial.h"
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
    pngtrial_info info;
    const pngtrial_status status = pngtrial_read_info(exact, size, &info);
    if (status == PNGTRIAL_OK && (uint64_t)info.width * info.height < 1U << 22U) {
        const pngtrial_options options = {.memory = memory};
        const pngtrial_layout layout = (pngtrial_layout)any(6);
        uint8_t *pixels = NULL;
        const pngtrial_status read = pngtrial_read_new(exact, size, &options, layout, &pixels, NULL);
        CHECK((read == PNGTRIAL_OK) == (pixels != NULL));
        CHECK(info.bits != 16U || read != PNGTRIAL_OK);
        pngtrial_free(pixels);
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
        const uint32_t sum = pt_crc(0, file + at + 4U, length + 4U);
        for (uint32_t k = 0; k < 4U; ++k) {
            file[at + 8U + length + k] = (uint8_t)(sum >> (24U - 8U * k));
        }
        at += length + 12U;
    }
}

/* What libpng makes of a picture. */
static uint8_t *write_theirs(const uint8_t *p, uint32_t w, uint32_t h, size_t *size) {
    png_image image = {.version = PNG_IMAGE_VERSION, .width = w, .height = h, .format = PNG_FORMAT_RGBA};
    png_alloc_size_t bytes = PNG_IMAGE_PNG_SIZE_MAX(image);
    uint8_t *file = malloc(bytes);
    CHECK(file != NULL && png_image_write_to_memory(&image, file, &bytes, 0, p, 0, NULL) != 0);
    *size = bytes;
    return file;
}

static void break_file(const uint8_t *file, size_t size) {
    uint8_t *broken = malloc(size + 64U);
    CHECK(broken != NULL);
    for (int round = 0; round < 24; ++round) {
        memcpy(broken, file, size);
        size_t length = size;
        const uint32_t early = any(3) != 0U && size > 80U ? 80U : (uint32_t)size; /* most is decided at the start */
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
        const pngtrial_picture picture = {
            .pixels = p, .stride = (size_t)w * 4U, .width = w, .height = h, .layout = PNGTRIAL_RGBA};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(pngtrial_write(&picture, NULL, &file, &size) == PNGTRIAL_OK);
        break_file(file, size);
        pngtrial_free(file);

        size = 0;
        file = write_theirs(p, w, h, &size);
        break_file(file, size);
        free(file);
        free(p);
    }
    printf("%u pictures from %u broken: nothing went outside\n", count, first);
    return 0;
}
