#ifndef PAG_ROWS_SINK_H
#define PAG_ROWS_SINK_H

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "layouts.h"
#include "pagella.h"

/* Rows as they arrive, which have to be all of them and in order. */
typedef struct arrived {
    uint8_t *pixels;
    size_t row;
    uint32_t height, next;
    uint32_t calls, most_calls; /* it fails after so many, but for 0 */
} arrived;

static inline bool take_rows(void *context, uint32_t first_row, uint32_t rows, const uint8_t *pixels, size_t stride) {
    arrived *a = context;
    CHECK(first_row == a->next && rows > 0U && rows <= a->height - first_row && stride >= a->row);
    a->calls += 1U;
    if (a->most_calls != 0U && a->calls > a->most_calls) {
        CHECK(a->calls == a->most_calls + 1U); /* nobody asks again */
        return false;
    }
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(a->pixels + (first_row + y) * a->row, pixels + y * stride, a->row);
    }
    a->next += rows;
    return true;
}

/* A part has the pixels of the whole, and what stands beside it in memory stays as it was. */
static inline void check_part(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                              pagella_rectangle part, const uint8_t *pixels, size_t stride) {
    const size_t bytes = bytes_of(layout);
    const size_t row = part.width * bytes;
    const size_t step = row + 3U;
    uint8_t *made = malloc(step * part.height);
    CHECK(made != NULL);
    memset(made, 0x5A, step * part.height);
    CHECK(pagella_read_part(file, size, options, layout, part, made, step) == PAGELLA_OK);
    for (uint32_t y = 0; y < part.height; ++y) {
        CHECK(memcmp(made + y * step, pixels + (part.top + y) * stride + part.left * bytes, row) == 0);
        CHECK(memcmp(made + y * step + row, "ZZZ", 3) == 0);
    }
    free(made);
}

static inline void check_parts(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                               const pagella_info *info, const uint8_t *pixels, size_t stride) {
    const uint32_t w = info->width;
    const uint32_t h = info->height;
    const pagella_rectangle parts[] = {
        {0, 0, w, 1U + h / 20U}, {w / 3U, h / 2U, 1U + w / 4U, 1U + h / 9U}, {w - 1U, h - 1U, 1, 1}, {0, 0, w, h}};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; ++i) {
        check_part(file, size, options, layout, parts[i], pixels, stride);
    }
}

/* Reading into a sink has to give what reading into memory gives: the same status, and the same pixels if any. */
static inline void check_rows(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                              pagella_status wanted, const uint8_t *pixels, size_t stride) {
    pagella_info info;
    CHECK(pagella_read_info(file, size, &info) == PAGELLA_OK);
    arrived a = {.row = (size_t)info.width * bytes_of(layout), .height = info.height};
    a.pixels = malloc(a.row * a.height);
    CHECK(a.pixels != NULL);
    const pagella_rows_sink sink = {take_rows, &a};
    CHECK(pagella_read_rows(file, size, options, layout, &sink) == wanted);
    for (uint32_t y = 0; wanted == PAGELLA_OK && y < a.height; ++y) {
        CHECK(a.next == a.height && memcmp(a.pixels + y * a.row, pixels + y * stride, a.row) == 0);
    }
    if (wanted == PAGELLA_OK) {
        check_parts(file, size, options, layout, &info, pixels, stride);
        a.most_calls = 1U + a.calls / 2U;
        a.calls = a.next = 0;
        /* How many calls there are may differ from time to time where pieces are not what a file says. */
        const pagella_status status = pagella_read_rows(file, size, options, layout, &sink);
        CHECK(status == (a.calls > a.most_calls ? PAGELLA_SINK_FAILED : PAGELLA_OK));
    }
    free(a.pixels);
}

#endif
