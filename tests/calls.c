/* calls: what the functions answer to arguments that make no sense, and to files that are not whole. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pngtrial.h"

enum {
    WIDTH = 70,
    HEIGHT = 50,
};

static uint8_t pixels[WIDTH * HEIGHT * 4];

static void write_calls(void) {
    uint8_t *const before = pixels;
    uint8_t *file = before;
    size_t size = 7;
    const pngtrial_picture good = {
        .pixels = pixels, .stride = (size_t)WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .layout = PNGTRIAL_RGBA};
    pngtrial_picture p = good;
    p.width = 0;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_BAD_ARGUMENT);
    p = good;
    p.height = 0;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_BAD_ARGUMENT);
    p = good;
    p.stride -= 1U;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_BAD_ARGUMENT);
    p = good;
    p.pixels = NULL;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_BAD_ARGUMENT);
    p = good;
    p.layout = (pngtrial_layout)99;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_BAD_ARGUMENT);
    p = good;
    p.height = 0x80000000U;
    CHECK(pngtrial_write(&p, NULL, &file, &size) == PNGTRIAL_TOO_LARGE);
    CHECK(file == before && size == 7U);
}

static void read_calls(void) {
    const pngtrial_picture picture = {
        .pixels = pixels, .stride = (size_t)WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .layout = PNGTRIAL_RGBA};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(pngtrial_write(&picture, NULL, &file, &size) == PNGTRIAL_OK);
    pngtrial_info info;
    CHECK(pngtrial_read_info(file, size, &info) == PNGTRIAL_OK);
    CHECK(info.width == WIDTH && info.height == HEIGHT && info.bits == 8U && info.has_alpha && !info.has_colours);
    static uint8_t back[sizeof pixels];
    const size_t stride = (size_t)WIDTH * 4U;
    CHECK(pngtrial_read(file, size, NULL, PNGTRIAL_RGBA, back, stride - 1U) == PNGTRIAL_BAD_ARGUMENT);
    CHECK(pngtrial_read(file, size, NULL, (pngtrial_layout)99, back, stride) == PNGTRIAL_BAD_ARGUMENT);
    CHECK(pngtrial_read(file, size, NULL, PNGTRIAL_RGBA, back, stride) == PNGTRIAL_OK);
    CHECK(memcmp(back, pixels, sizeof back) == 0);
    for (size_t cut = 0; cut < size; ++cut) {
        const pngtrial_status status = pngtrial_read(file, cut, NULL, PNGTRIAL_RGBA, back, stride);
        /* Behind the last pixel stand only the checksum of their chunk and the chunk for the end. */
        CHECK(status == ((cut + 16U < size) ? PNGTRIAL_CUT_OFF : PNGTRIAL_OK));
    }
    uint8_t *made = NULL;
    file[0] = 'X';
    CHECK(pngtrial_read_new(file, size, NULL, PNGTRIAL_RGBA, &made, NULL) == PNGTRIAL_NOT_PNG && made == NULL);
    pngtrial_free(file);
    pngtrial_free(NULL);
}

int main(void) {
    for (size_t i = 0; i < sizeof pixels; ++i) {
        pixels[i] = (uint8_t)((i % 7U != 0U) ? i / 40U : i * i / 9U);
    }
    write_calls();
    read_calls();
    puts("calls answer as they should");
    return 0;
}
