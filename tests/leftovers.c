/* leftovers first count: codes pieces while different bytes stand around them, and with memory that others used. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "deflate.h"

enum {
    MOST = 150000,
    WAYS = 3,
};

static uint64_t state;
static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

/* Rows of small numbers that may end in equal ones, of few colours, or of a pattern that would go on behind the end. */
static void draw(uint8_t *p, size_t size, size_t line, size_t step) {
    const uint32_t kind = any(4);
    const uint32_t few = 1U + any(9);
    const uint32_t period = 1U + any(3000);
    const size_t noisy = size - ((any(2) != 0U) ? any(40) : 0U) % size;
    for (size_t i = 0; i < size + PAG_DEFLATE_AROUND; ++i) {
        const uint8_t noise = (uint8_t)(any(few) - few / 2U);
        const uint8_t before = (i >= step) ? p[i - step] : 0U;
        p[i] = (kind == 0U)   ? ((i < noisy) ? noise : 0U)
               : (kind == 1U) ? ((any(few + 2U) != 0U) ? before : (uint8_t)any(256))
               : (kind == 2U) ? ((i >= period) ? p[i - period] : (uint8_t)any(256))
                              : ((any(3) == 0U && i >= line) ? p[i - line] : noise);
        if (i % line == 0U && i < size) {
            p[i] = (uint8_t)(kind == 0U ? 1U : 0U);
        }
    }
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    const uint32_t first = (uint32_t)strtoul(argv[1], NULL, 10);
    const uint32_t count = (uint32_t)strtoul(argv[2], NULL, 10);
    static const size_t steps[] = {1, 2, 3, 4, 6, 8};
    uint8_t *drawn = malloc(MOST + 2U * PAG_DEFLATE_AROUND);
    uint8_t *lines = malloc(MOST + 2U * PAG_DEFLATE_AROUND);
    uint8_t *coded[WAYS];
    pag_deflate *coders[2][WAYS]; /* quick ones, and thorough ones */
    CHECK(drawn != NULL && lines != NULL);
    for (int k = 0; k < WAYS; ++k) {
        coded[k] = malloc(pag_deflate_bound(MOST));
        coders[0][k] = pag_deflate_new(MOST, false);
        coders[1][k] = pag_deflate_new(MOST, true);
        CHECK(coded[k] != NULL && coders[0][k] != NULL && coders[1][k] != NULL);
    }
    for (uint32_t i = first; i < first + count; ++i) {
        state = i;
        (void)any(2);
        const size_t step = steps[any(6)];
        const size_t line = 1U + step * (1U + any(any(2) != 0U ? 30 : 3000));
        const size_t rows = 1U + any((uint32_t)(MOST / line));
        const size_t size = rows * line;
        draw(drawn, size, line, step);
        size_t got[WAYS];
        const uint32_t is_thorough = (i % 8U == 7U) ? 1 : 0;
        for (int k = 0; k < WAYS; ++k) { /* the last way leaves what the pattern goes on with */
            memset(lines, (k == 0) ? 0 : 255, MOST + 2U * PAG_DEFLATE_AROUND);
            memcpy(lines + PAG_DEFLATE_AROUND, drawn, size + ((k == 2) ? PAG_DEFLATE_AROUND : 0U));
            const pag_lines l = {.bytes = lines + PAG_DEFLATE_AROUND, .size = size, .line = line, .step = step};
            got[k] = pag_deflate_piece(coders[is_thorough][(i + (uint32_t)k) % WAYS], &l, true, coded[k]);
        }
        for (int k = 1; k < WAYS; ++k) {
            if (got[k] != got[0] || memcmp(coded[k], coded[0], got[0]) != 0) {
                printf("piece %" PRIu32 ": %zu rows of %zu bytes depend on what is around them\n", i, rows, line);
                return 1;
            }
        }
        if (i % 16U == 0U) { /* memory that nobody has used */
            pag_deflate **old = &coders[i / 16U % 2U][i / 32U % WAYS];
            pag_deflate_free(*old);
            *old = pag_deflate_new(MOST, i / 16U % 2U != 0U);
            CHECK(*old != NULL);
        }
    }
    printf("%" PRIu32 " pieces from %" PRIu32 ": what is around them does not matter\n", count, first);
    for (int k = 0; k < WAYS; ++k) {
        pag_deflate_free(coders[0][k]);
        pag_deflate_free(coders[1][k]);
        free(coded[k]);
    }
    free(lines);
    free(drawn);
    return 0;
}
