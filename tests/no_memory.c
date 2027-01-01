/* no_memory [step]: lets each request for memory fail in turn, while writing and while reading. With a step, only each
 * step-th one fails while large pictures are written, and the next picture or number of threads begins at another one.
 * Built with malloc, calloc and realloc wrapped by the linker. */
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pagella.h"

static _Atomic int left; /* requests until one fails; below 0 none does */

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *old, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *old, size_t size);

static int fails(void) {
    const int is_last = atomic_load(&left) >= 0 && atomic_fetch_sub(&left, 1) == 0;
    errno = is_last ? ENOMEM : errno; /* which the C library itself looks at */
    return is_last;
}

void *__wrap_malloc(size_t size) {
    return fails() ? NULL : __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size) {
    return fails() ? NULL : __real_calloc(count, size);
}

void *__wrap_realloc(void *old, size_t size) {
    return fails() ? NULL : __real_realloc(old, size);
}

enum {
    WIDTH = 900,
    HEIGHT = 700,
};

/* Until nothing fails any more: a profile and text that have to be compressed, or taken apart again. */
static void run_out_of_extras(void) {
    static const uint8_t pixels[4];
    static uint8_t profile[9000];
    memcpy(profile, "\0\0\x23\x28", 4);
    memcpy(profile + 16, "RGB ", 4);
    memcpy(profile + 36, "acsp", 4);
    const pagella_extras extras = {.icc = profile, .icc_size = sizeof profile, .xmp = profile + 36, .xmp_size = 4};
    const pagella_picture picture = {.pixels = pixels, .stride = 4, .width = 1, .height = 1, .layout = PAGELLA_RGBA};
    for (int n = 0, is_over = 0; is_over == 0; ++n) {
        uint8_t *file = NULL;
        size_t size = 0;
        pagella_extras *back = NULL;
        atomic_store(&left, n);
        pagella_status status = pagella_write(&picture, &(pagella_options){.extras = &extras}, &file, &size);
        CHECK((status == PAGELLA_OK) == (file != NULL));
        status = file != NULL ? pagella_read_extras(file, size, NULL, &back) : status;
        is_over = atomic_load(&left) >= 0;
        atomic_store(&left, -1);
        CHECK(status == PAGELLA_OK ? back != NULL && back->icc_size == sizeof profile && back->xmp_size == 4U
                                   : status == PAGELLA_NO_MEMORY && back == NULL);
        pagella_free(back);
        pagella_free(file);
    }
}

static void run_out_of_deep_pictures(void) {
    static uint16_t pixels[300 * 200];
    for (uint32_t i = 0; i < 300U * 200U; ++i) {
        pixels[i] = (uint16_t)(i * 7U);
    }
    const uint8_t *bytes = (const uint8_t *)pixels;
    const pagella_picture picture = {
        .pixels = bytes, .stride = 600, .width = 300, .height = 200, .layout = PAGELLA_GREY16};
    for (int n = 0, is_over = 0; is_over == 0; ++n) {
        uint8_t *file = NULL;
        uint8_t *back = NULL;
        size_t size = 0;
        atomic_store(&left, n);
        pagella_status status = pagella_write(&picture, NULL, &file, &size);
        status = file != NULL ? pagella_read_new(file, size, NULL, PAGELLA_GREY16, &back, NULL) : status;
        is_over = atomic_load(&left) >= 0;
        atomic_store(&left, -1);
        CHECK(status == PAGELLA_OK ? memcmp(back, bytes, sizeof pixels) == 0 : status == PAGELLA_NO_MEMORY);
        pagella_free(back);
        pagella_free(file);
    }
}

typedef struct long_file {
    uint8_t bytes[200000];
    size_t size;
} long_file;

static bool add_bytes(void *context, const uint8_t *data, size_t size) {
    long_file *f = context;
    CHECK(size <= sizeof f->bytes - f->size);
    memcpy(f->bytes + f->size, data, size);
    f->size += size;
    return true;
}

static bool give_stripes(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    (void)context;
    for (uint32_t y = 0; y < rows; ++y) {
        memset(pixels + y * stride, (int)((first_row + y) / 9U % 200U), stride);
    }
    return true;
}

static bool look_at_stripes(void *context, uint32_t first_row, uint32_t rows, const uint8_t *pixels, size_t stride) {
    (void)context;
    for (uint32_t y = 0; y < rows; ++y) {
        CHECK(pixels[y * stride + 5U] == (first_row + y) / 9U % 200U);
    }
    return true;
}

static void run_out_of_rows(void) {
    static long_file file;
    static uint8_t pixels[500 * 1000];
    const pagella_options options = {.threads = 3};
    const pagella_rows rows = {.read = give_stripes, .width = 1000, .height = 9000, .layout = PAGELLA_GREY};
    const pagella_rows_sink sink = {look_at_stripes, NULL};
    for (int n = 0, is_over = 0; is_over == 0; ++n) {
        file.size = 0;
        atomic_store(&left, n);
        pagella_status status = pagella_write_rows(&rows, &options, &(pagella_sink){add_bytes, &file});
        if (status == PAGELLA_OK) {
            status = pagella_read_rows(file.bytes, file.size, &options, PAGELLA_GREY, &sink);
        }
        if (status == PAGELLA_OK) {
            const pagella_rectangle part = {.left = 3, .top = 6000, .width = 500, .height = 1000};
            status = pagella_read_part(file.bytes, file.size, &options, PAGELLA_GREY, part, pixels, 500);
            CHECK(status != PAGELLA_OK || look_at_stripes(NULL, 6000, 1000, pixels, 500));
        }
        is_over = atomic_load(&left) >= 0;
        atomic_store(&left, -1);
        CHECK(status == PAGELLA_OK || status == PAGELLA_NO_MEMORY);
    }
}

/* Few colours, many, and some that let others through, so that all is written again twice. */
static pagella_status write_moving(uint8_t *pixels, uint8_t **file, size_t *size) {
    const pagella_picture picture = {
        .pixels = pixels, .stride = 160, .width = 40, .height = 40, .layout = PAGELLA_RGBA};
    pagella_animation_writer *writer = NULL;
    pagella_status status = pagella_animation_writer_open(&(pagella_animation){40, 40, 0}, NULL, &writer);
    memset(pixels, 255, 6400);
    for (uint32_t i = 0; status == PAGELLA_OK && i < 4U; ++i) {
        for (uint32_t k = i * 4U; k < 6400U && i > 0U; k += 4U * (4U - i)) {
            pixels[k] = (uint8_t)(k / 4U);
            pixels[k + 1U] = (uint8_t)(k / 1024U);
            pixels[k + 3U] = i == 3U ? 100 : 255;
        }
        status = pagella_animation_writer_add(writer, &picture, 70001);
    }
    status = status == PAGELLA_OK ? pagella_animation_writer_finish(writer, file, size) : status;
    pagella_animation_writer_close(writer);
    return status;
}

static void run_out_of_animations(void) {
    static uint8_t pixels[6400];
    static uint8_t back[6400];
    for (int n = 0, is_over = 0; is_over == 0; ++n) {
        uint8_t *file = NULL;
        size_t size = 0;
        pagella_player *player = NULL;
        pagella_shown shown = {0};
        atomic_store(&left, n);
        pagella_status status = write_moving(pixels, &file, &size);
        CHECK((status == PAGELLA_OK) == (file != NULL));
        if (status == PAGELLA_OK) {
            status = pagella_player_open(file, size, NULL, PAGELLA_RGBA, &player);
        }
        while (status == PAGELLA_OK && !shown.is_end) {
            status = pagella_player_next(player, back, 160, &shown);
        }
        is_over = atomic_load(&left) >= 0;
        atomic_store(&left, -1);
        CHECK(status == PAGELLA_OK ? memcmp(back, pixels, sizeof back) == 0 : status == PAGELLA_NO_MEMORY);
        CHECK(status != PAGELLA_OK || shown.start == 4U * 70001U);
        pagella_player_close(player);
        pagella_free(file);
    }
}

int main(int argc, char **argv) {
    const int step = argc > 1 ? atoi(argv[1]) : 1;
    int round = 0;
    CHECK(step > 0);
    run_out_of_animations();
    run_out_of_rows();
    run_out_of_extras();
    run_out_of_deep_pictures();
    uint8_t *p = __real_malloc(WIDTH * HEIGHT * 3);
    CHECK(p != NULL);
    for (int kind = 0; kind < 3; ++kind) {
        for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
            const uint32_t x = i % WIDTH;
            const uint32_t y = i / WIDTH;
            const uint32_t noise = i * 2654435761U >> 29U;
            const int is_photo = kind == 1 || (kind == 2 && x > WIDTH / 2);
            p[i * 3U] = (uint8_t)(is_photo ? x / 4U + noise : x / 9U * (y / 13U) % 200U);
            p[i * 3U + 1U] = (uint8_t)(is_photo ? y / 4U + noise : x / 9U % 50U);
            p[i * 3U + 2U] = (uint8_t)(is_photo ? x + y : 7U);
        }
        const pagella_picture picture = {.pixels = p, .stride = WIDTH * 3, .width = WIDTH, .height = HEIGHT};
        uint8_t *file = NULL;
        size_t size = 0;
        atomic_store(&left, -1);
        const bool is_read_often = kind == 2;
        CHECK(pagella_write(&picture, &(pagella_options){.is_read_often = is_read_often}, &file, &size) == PAGELLA_OK);
        for (uint32_t threads = 1; threads <= 4U; threads += 3U) {
            const pagella_options options = {.threads = threads, .is_read_often = is_read_often};
            int n = round++ % step;
            for (;; n += step) {
                uint8_t *other = NULL;
                size_t other_size = 0;
                atomic_store(&left, n);
                const pagella_status status = pagella_write(&picture, &options, &other, &other_size);
                const int is_over = atomic_load(&left) >= 0;
                atomic_store(&left, -1);
                if (status == PAGELLA_OK) { /* some requests can be done without */
                    CHECK(other_size == size && memcmp(other, file, size) == 0);
                } else {
                    CHECK(status == PAGELLA_NO_MEMORY && other == NULL);
                }
                pagella_free(other);
                if (is_over) {
                    break;
                }
            }
            printf("writing, %u threads: %d requests\n", threads, n);
        }
        int n = 0;
        for (;; ++n) {
            uint8_t *back = NULL;
            atomic_store(&left, n);
            const pagella_status status = pagella_read_new(
                file, size, &(pagella_options){.threads = 1U + (uint32_t)n % 4U}, PAGELLA_RGB, &back, NULL);
            const int is_over = atomic_load(&left) >= 0;
            atomic_store(&left, -1);
            CHECK(status == PAGELLA_OK ? memcmp(back, p, WIDTH * HEIGHT * 3) == 0 : status == PAGELLA_NO_MEMORY);
            pagella_free(back);
            if (is_over) {
                break;
            }
        }
        printf("reading: %d requests\n", n);
        pagella_free(file);
    }
    free(p);
    return 0;
}
