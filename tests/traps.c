/* traps: files made by hand, each for one place of the reader where a small lie could do harm, or where a rare truth
 * could be taken for a lie. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "chunks.h"
#include "odd_stream.h"
#include "pagella.h"
#include "sums.h"

enum {
    WINDOW = 32768,
    WORK = 192 * 1024, /* what the reader unpacks at once */
};

typedef struct file {
    uint8_t *at;
    size_t size;
} file;

static void add(file *f, const char *name, const void *data, size_t size) {
    f->at = realloc(f->at, f->size + size + 12U);
    CHECK(f->at != NULL);
    memmove(f->at + f->size + 8U, (size != 0U) ? data : f->at, size);
    f->size += pag_end_chunk(f->at + f->size, name, size);
}

static file begin(uint32_t width, uint32_t height, uint8_t bits, pag_kind kind) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    file f = {.at = malloc(8), .size = 8};
    CHECK(f.at != NULL);
    memcpy(f.at, signature, 8);
    uint8_t head[13] = {[8] = bits, [9] = (uint8_t)kind};
    pag_store_number(head, width);
    pag_store_number(head + 4, height);
    add(&f, "IHDR", head, sizeof head);
    return f;
}

/* In the codes that the format brings along. */
static void put_literal(odd *o, uint32_t byte) {
    for (uint32_t i = 8; i > 0U; --i) {
        put_bits(o, (0x30U + byte) >> (i - 1U) & 1U, 1);
    }
}

/* The byte before, 258 times. */
static void put_run(odd *o) {
    put_bits(o, 0xA3, 8);
    put_bits(o, 0, 5);
}

/* Rows that end behind the bytes that are unpacked at once, and more copies behind them. */
static void go_on_behind_the_rows(void) {
    const uint32_t size = WINDOW + WORK + 256U;
    file f = begin(1, size / 2U, 8, PAG_GREY);
    uint8_t numbers[26] = {[3] = 1};
    add(&f, "acTL", numbers, 8);
    add(&f, "IDAT", numbers, 8); /* a still picture that nobody asks for */
    memset(numbers, 0, sizeof numbers);
    pag_store_number(numbers + 4, 1);
    pag_store_number(numbers + 8, size / 2U);
    add(&f, "fcTL", numbers, sizeof numbers);
    odd o = {0};
    put_bits(&o, 0x01000000U, 32);
    put_bits(&o, 0x0178, 16);
    put_bits(&o, 3, 3);
    for (uint32_t i = 0; i < size % 258U; ++i) {
        put_literal(&o, 0);
    }
    for (uint32_t i = 0; i < size / 258U + 40U; ++i) {
        put_run(&o);
    }
    add(&f, "fdAT", o.out, o.out_size);
    add(&f, "IEND", NULL, 0);
    pagella_player *player = NULL;
    pagella_shown shown;
    uint8_t *pixels = malloc(size / 2U);
    CHECK(pixels != NULL && pagella_player_open(f.at, f.size, NULL, PAGELLA_GREY, &player) == PAGELLA_OK);
    CHECK(pagella_player_next(player, pixels, 1, &shown) == PAGELLA_DAMAGED);
    pagella_player_close(player);
    free(pixels);
    free(o.out);
    free(f.at);
}

/* A row has 2^32 + 20 bytes in the memory of the player, which are 20 for a careless machine of 32 bits. */
static void play_wide(void) {
    file f = begin((1U << 30U) + 5U, 1, 8, PAG_GREY);
    add(&f, "acTL", (const uint8_t[8]){[3] = 1}, 8);
    add(&f, "IDAT", NULL, 0);
    pagella_player *player = NULL;
    const pagella_options options = {.memory = 1U << 20U};
    CHECK(pagella_player_open(f.at, f.size, &options, PAGELLA_GREY, &player) == PAGELLA_TOO_LARGE);
    free(f.at);
}

int main(void) {
    go_on_behind_the_rows();
    play_wide();
    printf("files made by hand: all as they should be\n");
    return 0;
}
