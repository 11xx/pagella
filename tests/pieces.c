/* pieces: what a file says about parts that can be read by themselves may be right, wrong or old. The pixels have to be
 * those of reading in order, and threads are only started where they can help. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "chunks.h"
#include "pagella.h"
#include "sums.h"

enum {
    WIDTH = 1200,
    HEIGHT = 1100,
    LINE = WIDTH * 3,
    MOST_CHUNKS = 4096,
};

static int started; /* threads, since it was last looked at */

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*run)(void *), void *argument);
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*run)(void *), void *argument);

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*run)(void *), void *argument) {
    started += 1;
    return __real_pthread_create(thread, attributes, run, argument);
}

typedef struct bytes {
    uint8_t *at;
    size_t size;
} bytes;

static uint8_t *draw(uint32_t width, uint32_t height) {
    uint8_t *p = malloc((size_t)width * height * 3U);
    CHECK(p != NULL);
    for (uint32_t i = 0; i < width * height; ++i) {
        const uint32_t x = i % width;
        const uint32_t y = i / width;
        const uint32_t noise = (x * 7919U + y * 104729U) * 2654435761U >> 27U;
        const uint32_t v =
            (x / 90U + y / 70U) % 3U == 0U ? 0x445566U : (x / 4U + noise) << 16U | (y / 3U + noise) << 8U;
        p[i * 3U] = (uint8_t)(v >> 16U);
        p[i * 3U + 1U] = (uint8_t)(v >> 8U);
        p[i * 3U + 2U] = (uint8_t)(v + x / 5U);
    }
    return p;
}

static bytes write_mine(const uint8_t *pixels) {
    const pagella_picture picture = {
        .pixels = pixels, .stride = LINE, .width = WIDTH, .height = HEIGHT, .layout = PAGELLA_RGB};
    bytes b = {0};
    CHECK(pagella_write(&picture, NULL, &b.at, &b.size) == PAGELLA_OK);
    return b;
}

static bytes write_theirs(const uint8_t *pixels) {
    png_image image = {.version = PNG_IMAGE_VERSION, .width = WIDTH, .height = HEIGHT, .format = PNG_FORMAT_RGB};
    png_alloc_size_t size = PNG_IMAGE_PNG_SIZE_MAX(image);
    bytes b = {.at = malloc(size)};
    CHECK(b.at != NULL && png_image_write_to_memory(&image, b.at, &size, 0, pixels, 0, NULL) != 0);
    b.size = size;
    return b;
}

/* The places of all chunks of a name. */
static uint32_t find(const bytes *b, const char *name, size_t *places) {
    uint32_t count = 0;
    for (size_t at = PAG_SIGNATURE; b->size - at >= 12U; at += (size_t)pag_number(b->at + at) + 12U) {
        if (memcmp(b->at + at + 4U, name, 4) == 0) {
            CHECK(count < MOST_CHUNKS);
            places[count++] = at;
        }
    }
    return count;
}

static void put_number(uint8_t *to, uint32_t value) {
    for (uint32_t i = 0; i < 4U; ++i) {
        to[i] = (uint8_t)(value >> (24U - 8U * i));
    }
}

/* Puts a chunk at a place, over as many bytes as cut. */
static bytes put_chunk(const bytes *b, size_t at, size_t cut, const char *name, const uint8_t *data, uint32_t length) {
    bytes n = {.size = b->size - cut + length + 12U};
    n.at = malloc(n.size);
    CHECK(n.at != NULL);
    memcpy(n.at, b->at, at);
    put_number(n.at + at, length);
    memcpy(n.at + at + 4U, name, 4);
    memcpy(n.at + at + 8U, data, length);
    put_number(n.at + at + 8U + length, pag_crc(0, n.at + at + 4U, length + 4U));
    memcpy(n.at + at + 12U + length, b->at + at + cut, b->size - at - cut);
    return n;
}

/* Reads on several threads and on one. Both have to say the same. Returns how many threads were started for it. */
static int read_both(const bytes *b, const uint8_t *pixels, pagella_status wanted) {
    uint8_t *exact = malloc(b->size);
    uint8_t *p = malloc((size_t)LINE * HEIGHT);
    CHECK(exact != NULL && p != NULL);
    memcpy(exact, b->at, b->size);
    int counts[2] = {0};
    for (int alone = 0; alone < 2; ++alone) {
        const pagella_options options = {.threads = (alone != 0) ? 1U : 4U};
        started = 0;
        CHECK(pagella_read(exact, b->size, &options, PAGELLA_RGB, p, LINE) == wanted);
        CHECK(wanted != PAGELLA_OK || memcmp(p, pixels, (size_t)LINE * HEIGHT) == 0);
        counts[alone] = started;
    }
    CHECK(counts[1] == 0);
    free(p);
    free(exact);
    return counts[0];
}

static void read_mine(const uint8_t *pixels) {
    static size_t pixel_chunks[MOST_CHUNKS];
    size_t at;
    const bytes b = write_mine(pixels);
    CHECK(find(&b, PAG_PIECES_NAME, &at) == 1U && read_both(&b, pixels, PAGELLA_OK) > 0);
    const uint32_t count = find(&b, "IDAT", pixel_chunks);

    /* A longer chunk may mean something else one day. */
    uint8_t longer[8] = {0};
    memcpy(longer, b.at + at + 8U, 4);
    bytes other = put_chunk(&b, at, 16, PAG_PIECES_NAME, longer, 8);
    CHECK(read_both(&other, pixels, PAGELLA_OK) == 0);
    free(other.at);

    /* More pixels than there should be do no harm, but they have to be whole. */
    other = put_chunk(&b, b.size - 12U, 0, "IDAT", longer, 8);
    (void)read_both(&other, pixels, PAGELLA_OK);
    other.at[other.size - 13U] ^= 1U;
    (void)read_both(&other, pixels, PAGELLA_DAMAGED);
    free(other.at);

    /* Wrong heights of pieces. */
    const uint32_t rows = pag_number(b.at + at + 8U);
    const uint32_t wrong[] = {0, 1, rows - 1U, rows + 1U, rows * 2U, HEIGHT - 1U, HEIGHT, UINT32_MAX};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        uint8_t number[4];
        put_number(number, wrong[i]);
        other = put_chunk(&b, at, 16, PAG_PIECES_NAME, number, 4);
        (void)read_both(&other, pixels, PAGELLA_OK);
        free(other.at);
    }
    free(b.at);
    CHECK(count > 3U);
}

typedef struct band {
    uint32_t first, rows, offset;
} band;

/* The file with a chunk about bands instead of what it says about pieces, or in front of the pixels. */
static bytes with_bands(const bytes *b, const band *bands, uint32_t count) {
    uint8_t data[4 + 12 * 8];
    put_number(data, count);
    for (uint32_t i = 0; i < count; ++i) {
        put_number(data + 4U + i * 12U, bands[i].first);
        put_number(data + 8U + i * 12U, bands[i].rows);
        put_number(data + 12U + i * 12U, bands[i].offset);
    }
    size_t at = 0;
    const bool has_pieces = find(b, PAG_PIECES_NAME, &at) != 0U;
    static size_t pixel_chunks[MOST_CHUNKS];
    (void)find(b, "IDAT", pixel_chunks);
    return put_chunk(b, has_pieces ? at : pixel_chunks[0], has_pieces ? 16U : 0U, PAG_BANDS_NAME, data,
                     4U + count * 12U);
}

/* Own pieces make sound bands, and those of others end in the middle of anything. */
static void read_bands(const uint8_t *pixels, bool is_mine) {
    static size_t chunks[MOST_CHUNKS];
    const bytes b = is_mine ? write_mine(pixels) : write_theirs(pixels);
    const uint32_t count = find(&b, "IDAT", chunks);
    size_t at = 0;
    const uint32_t rows = is_mine && find(&b, PAG_PIECES_NAME, &at) != 0U ? pag_number(b.at + at + 8U) : HEIGHT / count;
    for (uint32_t n = 2; n <= 4U; ++n) {
        band bands[4];
        const uint32_t each = count / n;
        const uint32_t first = 12U + 4U + n * 12U;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t begin = i * each * rows;
            bands[i] = (band){begin, (i + 1U == n) ? HEIGHT - begin : each * rows,
                              first + (uint32_t)(chunks[i * each] - chunks[0])};
        }
        bytes made = with_bands(&b, bands, n);
        CHECK((read_both(&made, pixels, PAGELLA_OK) > 0) == true);
        free(made.at);
        for (uint32_t wrong = 0; wrong < 9U; ++wrong) {
            band w[4];
            memcpy(w, bands, sizeof w);
            band *last = &w[n - 1U];
            const uint32_t values[9] = {last->first + 1U,  last->rows - 1U,   last->offset + 1U,
                                        last->offset + 12, w[0].offset,       0,
                                        UINT32_MAX,        last->rows - rows, last->first - rows};
            uint32_t *const fields[9] = {&last->first,  &last->rows, &last->offset, &last->offset, &last->offset,
                                         &last->offset, &w[0].rows,  &last->rows,   &last->first};
            *fields[wrong] = values[wrong];
            made = with_bands(&b, w, n);
            CHECK(read_both(&made, pixels, PAGELLA_OK) == 0);
            free(made.at);
        }
        /* The right chunk but another row, as after a program that cut some off. */
        band moved[4];
        memcpy(moved, bands, sizeof moved);
        moved[n - 1U].first += 1U;
        moved[n - 1U].rows -= 1U;
        moved[n - 2U].rows += 1U;
        made = with_bands(&b, moved, n);
        (void)read_both(&made, pixels, PAGELLA_OK);
        free(made.at);
    }
    free(b.at);
}

int main(void) {
    uint8_t *pixels = draw(WIDTH, HEIGHT);
    read_mine(pixels);
    read_bands(pixels, true);
    read_bands(pixels, false);
    free(pixels);
    printf("pieces and bands: always the same pixels\n");
    return 0;
}
