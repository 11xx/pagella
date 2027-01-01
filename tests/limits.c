/* limits [step]: the most bytes that reading may take beside file and pixels, for every way to read and for limits that
 * are just enough and just not. Requests that the system refuses are told apart. With a step, only each step-th of the
 * long pictures is written. Built with malloc and its kin wrapped. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pagella.h"

enum {
    SIDE = 400,
    FRONT = 16, /* bytes before each block, which hold its size */
    NOTE = 60000,
};

static _Atomic size_t taken, most_taken;
static _Atomic int left; /* requests until one fails; below 0 none does */

void *__real_malloc(size_t size);
void __real_free(void *memory);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *old, size_t size);
void __wrap_free(void *memory);

void *__wrap_malloc(size_t size) {
    uint8_t *block = NULL;
    if (atomic_load(&left) < 0 || atomic_fetch_sub(&left, 1) != 0) {
        block = __real_malloc(FRONT + size);
    }
    if (block == NULL) {
        return NULL;
    }
    memcpy(block, &size, sizeof size);
    const size_t now = atomic_fetch_add(&taken, size) + size;
    size_t most = atomic_load(&most_taken);
    while (now > most && !atomic_compare_exchange_weak(&most_taken, &most, now)) {
    }
    return block + FRONT;
}

void __wrap_free(void *memory) {
    if (memory != NULL) {
        size_t size;
        memcpy(&size, (uint8_t *)memory - FRONT, sizeof size);
        atomic_fetch_sub(&taken, size);
        __real_free((uint8_t *)memory - FRONT);
    }
}

void *__wrap_calloc(size_t count, size_t size) {
    void *block = __wrap_malloc(count * size); /* a compiler would make malloc and memset this function again */
    return (block != NULL) ? memset(block, 0, count * size) : NULL;
}

void *__wrap_realloc(void *old, size_t size) {
    void *block = __wrap_malloc(size);
    if (block != NULL && old != NULL) {
        size_t before;
        memcpy(&before, (uint8_t *)old - FRONT, sizeof before);
        memcpy(block, old, (before < size) ? before : size);
        __wrap_free(old);
    }
    return block;
}

typedef struct file {
    uint8_t *at;
    size_t size;
} file;

static uint8_t pixels[SIDE * SIDE * 4];

static void draw(uint32_t frame) {
    for (uint32_t i = 0; i < SIDE * SIDE; ++i) {
        const uint32_t noise = (i + frame) * 2654435761U >> 27U;
        const uint8_t made[4] = {(uint8_t)(i % SIDE / 4U + noise), (uint8_t)(i / SIDE), (uint8_t)noise,
                                 (uint8_t)(255U - noise)};
        memcpy(pixels + (size_t)i * 4U, made, 4);
    }
}

/* A picture with a profile and text, or an animation. */
static file write_file(bool is_moving) {
    static uint8_t profile[NOTE];
    static uint8_t text[NOTE];
    memcpy(profile, "\0\0\xEA\x60", 4);
    memcpy(profile + 16, "RGB ", 4);
    memcpy(profile + 36, "acsp", 4);
    memset(text, 'a', sizeof text);
    const pagella_extras extras = {.icc = profile, .icc_size = NOTE, .xmp = text, .xmp_size = NOTE};
    const pagella_options options = {.extras = &extras};
    const pagella_picture picture = {pixels, SIDE * 4, SIDE, SIDE, PAGELLA_RGBA};
    file f = {0};
    draw(0);
    if (!is_moving) {
        CHECK(pagella_write(&picture, &options, &f.at, &f.size) == PAGELLA_OK);
        return f;
    }
    pagella_animation_writer *writer = NULL;
    CHECK(pagella_animation_writer_open(&(pagella_animation){SIDE, SIDE, 0}, &options, &writer) == PAGELLA_OK);
    for (uint32_t i = 0; i < 3U; ++i) {
        draw(i);
        CHECK(pagella_animation_writer_add(writer, &picture, 100) == PAGELLA_OK);
    }
    CHECK(pagella_animation_writer_finish(writer, &f.at, &f.size) == PAGELLA_OK);
    pagella_animation_writer_close(writer);
    return f;
}

static bool drop_rows(void *context, uint32_t first_row, uint32_t rows, const uint8_t *from, size_t stride) {
    (void)context, (void)first_row, (void)rows, (void)from, (void)stride;
    return true;
}

static pagella_status read_somehow(const file *f, uint32_t way, const pagella_options *options) {
    if (way < 2U) {
        return pagella_read(f->at, f->size, options, PAGELLA_RGBA, pixels, SIDE * 4);
    }
    if (way == 2U) {
        return pagella_read_rows(f->at, f->size, options, PAGELLA_RGBA, &(pagella_rows_sink){drop_rows, NULL});
    }
    if (way == 6U) {
        const pagella_rectangle part = {.left = 9, .top = SIDE / 3, .width = 99, .height = SIDE / 3};
        return pagella_read_part(f->at, f->size, options, PAGELLA_RGBA, part, pixels, SIDE * 4);
    }
    if (way == 3U) {
        pagella_extras *extras = NULL;
        const pagella_status status = pagella_read_extras(f->at, f->size, options, &extras);
        CHECK((status == PAGELLA_OK) == (extras != NULL && extras->icc_size == NOTE && extras->xmp_size == NOTE));
        pagella_free(extras);
        return status;
    }
    pagella_player *player = NULL;
    pagella_shown shown = {0};
    pagella_status status = pagella_player_open(f->at, f->size, options, PAGELLA_RGBA, &player);
    while (status == PAGELLA_OK && !shown.is_end) {
        status = pagella_player_next(player, pixels, SIDE * 4, &shown);
    }
    pagella_player_close(player);
    return status;
}

static bool draw_black(void *context, uint32_t first_row, uint32_t rows, uint8_t *to, size_t stride) {
    (void)context, (void)first_row;
    memset(to, 0, rows * stride);
    return true;
}

static bool drop_bytes(void *context, const uint8_t *data, size_t size) {
    (void)context, (void)data, (void)size;
    return true;
}

/* A long picture of two colours, whose pixels take 32 or 64 times as much as its rows in the file. */
static void write_long(pagella_layout layout, uint32_t threads, bool is_read_often) {
    static const uint16_t colours[8] = {0, 0, 0, 0, 65535, 65535, 65535, 65535};
    const pagella_rows rows = {.read = draw_black,
                               .width = 4000,
                               .height = 6000,
                               .layout = layout,
                               .colours = (const uint8_t *)colours + (layout == PAGELLA_RGBA ? 4 : 0),
                               .colour_count = 2};
    const pagella_options options = {.threads = threads, .is_read_often = is_read_often};
    const size_t before = atomic_load(&taken);
    atomic_store(&most_taken, before);
    CHECK(pagella_write_rows(&rows, &options, &(pagella_sink){drop_bytes, NULL}) == PAGELLA_OK);
    CHECK(atomic_load(&most_taken) - before < threads * (size_t)(is_read_often ? 16000000 : 8000000));
}

/* A file whose pieces have a megabyte of 1 bit a pixel, which is 64 MB in the largest layouts. */
static void read_long(void) {
    enum { WIDTH = 4000, HEIGHT = 5000 };
    uint8_t *black = calloc(WIDTH, HEIGHT);
    CHECK(black != NULL);
    black[1] = 255;
    const pagella_picture picture = {black, WIDTH, WIDTH, HEIGHT, PAGELLA_GREY};
    file f = {0};
    CHECK(pagella_write(&picture, &(pagella_options){.is_read_often = true}, &f.at, &f.size) == PAGELLA_OK);
    free(black);
    const size_t before = atomic_load(&taken);
    atomic_store(&most_taken, before);
    const pagella_rows_sink sink = {drop_rows, NULL};
    CHECK(pagella_read_rows(f.at, f.size, &(pagella_options){.threads = 3}, PAGELLA_RGBA16, &sink) == PAGELLA_OK);
    CHECK(atomic_load(&most_taken) - before < 3U * (size_t)9000000);
    pagella_free(f.at);
}

static pagella_status read_noise(const file *f, uint32_t way, size_t memory, uint32_t side, uint8_t *to) {
    const pagella_options options = {.threads = 4, .memory = memory};
    const size_t stride = (size_t)side * 4U;
    if (way == 0U) {
        return pagella_read(f->at, f->size, &options, PAGELLA_RGBA, to, stride);
    }
    if (way == 1U) {
        return pagella_read_rows(f->at, f->size, &options, PAGELLA_RGBA, &(pagella_rows_sink){drop_rows, NULL});
    }
    pagella_player *player = NULL;
    pagella_shown shown;
    pagella_status status = pagella_player_open(f->at, f->size, &options, PAGELLA_RGBA, &player);
    status = (status == PAGELLA_OK) ? pagella_player_next(player, to, stride, &shown) : status;
    pagella_player_close(player);
    return status;
}

/* One byte less than reading on several threads takes is too little for that. */
static void read_just_below(void) {
    enum { WIDE = 1100 };
    uint8_t *noise = malloc(WIDE * WIDE * 4);
    CHECK(noise != NULL);
    for (uint32_t i = 0; i < WIDE * WIDE; ++i) {
        const uint32_t v = (i ^ i >> 7U) * 2654435761U;
        const uint8_t made[4] = {(uint8_t)(v >> 27U), (uint8_t)(v >> 19U & 31U), (uint8_t)(v >> 11U & 31U), 255};
        memcpy(noise + (size_t)i * 4U, made, 4);
    }
    file f = {0};
    CHECK(pagella_write(&(pagella_picture){noise, WIDE * 4, WIDE, WIDE, PAGELLA_RGBA}, NULL, &f.at, &f.size) ==
          PAGELLA_OK);
    for (uint32_t way = 0; way < 6U; ++way) {
        if (way == 3U) { /* without the chunk about pieces, which stands right behind the first one */
            CHECK(memcmp(f.at + 37, "piEC", 4) == 0);
            memmove(f.at + 33, f.at + 49, f.size - 49U);
            f.size -= 16U;
        }
        const size_t before = atomic_load(&taken);
        size_t limit = 1000000000;
        size_t most = 0;
        for (uint32_t i = 0; i < 2U; ++i) {
            atomic_store(&most_taken, before);
            const pagella_status status = read_noise(&f, way % 3U, limit, WIDE, noise);
            CHECK(status == PAGELLA_OK || (i != 0U && status == PAGELLA_TOO_LARGE));
            most = atomic_load(&most_taken) - before;
            CHECK(most <= limit);
            limit = most - 1U;
        }
    }
    pagella_free(f.at);
    free(noise);
}

int main(int argc, char **argv) {
    const uint32_t step = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
    CHECK(step > 0U);
    atomic_store(&left, -1);
    for (uint32_t i = 0; i < 8U; i += step) {
        write_long((i & 1U) != 0U ? PAGELLA_RGBA16 : PAGELLA_RGBA, (i & 2U) != 0U ? 3U : 1U, (i & 4U) != 0U);
    }
    read_long();
    read_just_below();
    for (uint32_t way = 0; way < 7U; ++way) {
        const file f = write_file(way == 5U);
        const size_t before = atomic_load(&taken);
        uint32_t read = 0;
        for (size_t limit = 1; limit < 20000000U; limit += limit / 40U + 1U) {
            const pagella_options options = {.threads = (way == 0U) ? 1U : 4U, .memory = limit};
            atomic_store(&most_taken, before);
            const pagella_status status = read_somehow(&f, way, &options);
            const size_t most = atomic_load(&most_taken) - before;
            if (most > limit || (status != PAGELLA_OK && status != PAGELLA_TOO_LARGE)) {
                printf("way %u took %zu bytes of %zu: %s\n", way, most, limit, pagella_status_text(status));
                return 1;
            }
            read += (status == PAGELLA_OK) ? 1U : 0U;
        }
        CHECK(read > 20U && atomic_load(&taken) == before);
        /* There is a limit, but it is the system that has no more. */
        const pagella_options options = {.memory = 100000000};
        for (int n = 0, is_over = 0; is_over == 0; ++n) {
            atomic_store(&left, n);
            const pagella_status status = read_somehow(&f, way, &options);
            is_over = atomic_load(&left) >= 0;
            atomic_store(&left, -1);
            CHECK(status == PAGELLA_NO_MEMORY || status == PAGELLA_OK);
        }
        pagella_free(f.at);
    }
    printf("no way takes more memory than it may\n");
    return 0;
}
