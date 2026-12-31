/* calls: what the functions answer to arguments that make no sense, and to files that are not whole. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pagella.h"

enum {
    WIDTH = 70,
    HEIGHT = 50,
};

static uint8_t pixels[WIDTH * HEIGHT * 4];

static void write_calls(void) {
    uint8_t *const before = pixels;
    uint8_t *file = before;
    size_t size = 7;
    const pagella_picture good = {
        .pixels = pixels, .stride = (size_t)WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .layout = PAGELLA_RGBA};
    pagella_picture p = good;
    p.width = 0;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p = good;
    p.height = 0;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p = good;
    p.stride -= 1U;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p = good;
    p.pixels = NULL;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p = good;
    p.layout = (pagella_layout)99;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p = good;
    p.height = 0x80000000U;
    CHECK(pagella_write(&p, NULL, &file, &size) == PAGELLA_TOO_LARGE);
    CHECK(file == before && size == 7U);
}

static bool never_read(void *context, uint32_t first_row, uint32_t rows, uint8_t *to, size_t stride) {
    (void)context, (void)first_row, (void)rows, (void)to, (void)stride;
    CHECK(false);
    return false;
}

static bool never_write(void *context, const uint8_t *data, size_t size) {
    (void)context, (void)data, (void)size;
    CHECK(false);
    return false;
}

/* A row of noise that needs a longer chunk than there can be. */
static void write_too_wide(void) {
    const pagella_rows rows = {.read = never_read, .width = 0x7FFFFFFF / 8, .height = 1, .layout = PAGELLA_RGBA16};
    CHECK(pagella_write_rows(&rows, NULL, &(pagella_sink){never_write, NULL}) == PAGELLA_TOO_LARGE);
}

static void read_calls(void) {
    const pagella_picture picture = {
        .pixels = pixels, .stride = (size_t)WIDTH * 4U, .width = WIDTH, .height = HEIGHT, .layout = PAGELLA_RGBA};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(pagella_write(&picture, NULL, &file, &size) == PAGELLA_OK);
    pagella_info info;
    CHECK(pagella_read_info(file, size, &info) == PAGELLA_OK);
    CHECK(info.width == WIDTH && info.height == HEIGHT && info.bits == 8U && info.has_alpha && !info.has_colours);
    static uint8_t back[sizeof pixels];
    const size_t stride = (size_t)WIDTH * 4U;
    CHECK(pagella_read(file, size, NULL, PAGELLA_RGBA, back, stride - 1U) == PAGELLA_BAD_ARGUMENT);
    CHECK(pagella_read(file, size, NULL, (pagella_layout)99, back, stride) == PAGELLA_BAD_ARGUMENT);
    CHECK(pagella_read(file, size, NULL, PAGELLA_RGBA, back, stride) == PAGELLA_OK);
    CHECK(memcmp(back, pixels, sizeof back) == 0);
    for (size_t cut = 0; cut < size; ++cut) {
        const pagella_status status = pagella_read(file, cut, NULL, PAGELLA_RGBA, back, stride);
        /* Behind the last pixel stand only the checksum of their chunk and the chunk for the end. */
        CHECK(status == ((cut + 16U < size) ? PAGELLA_CUT_OFF : PAGELLA_OK));
    }
    pagella_extras *extras = NULL;
    CHECK(pagella_read_extras(file, size, NULL, &extras) == PAGELLA_OK && extras != NULL && extras->icc == NULL);
    pagella_free(extras);
    uint8_t *made = NULL;
    file[0] = 'X';
    CHECK(pagella_read_new(file, size, NULL, PAGELLA_RGBA, &made, NULL) == PAGELLA_NOT_PNG && made == NULL);
    pagella_free(file);
    pagella_free(NULL);
}

int main(void) {
    for (size_t i = 0; i < sizeof pixels; ++i) {
        pixels[i] = (uint8_t)((i % 7U != 0U) ? i / 40U : i * i / 9U);
    }
    write_calls();
    write_too_wide();
    read_calls();
    puts("calls answer as they should");
    return 0;
}
