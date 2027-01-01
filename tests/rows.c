/* rows first count [step]: writes pictures whose rows come from a function into a sink. Small ones have to give the file
 * that they give from memory, long ones the same for any number of threads and with exact pixels. With a step, only each
 * step-th of the samples that may differ at the very end does. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "layouts.h"
#include "pagella.h"
#include "rows_sink.h"

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

/* A picture that is drawn as it is asked for. */
typedef struct drawn {
    pagella_rows rows;
    uint32_t next, calls, most_calls; /* it fails after so many, but for 0 */
    const uint8_t *set; /* pixels to choose from, or null for slopes with noise */
    uint32_t set_count;
    bool is_read_often;
} drawn;

static bool draw_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    drawn *d = context;
    const uint32_t bytes = bytes_of(d->rows.layout);
    const uint32_t turn = looks[d->rows.layout].bits == 16U && !is_little(); /* the same samples in all orders */
    CHECK(first_row == d->next && rows > 0U && rows <= d->rows.height - first_row);
    CHECK(stride >= (size_t)d->rows.width * bytes);
    d->calls += 1U;
    if (d->most_calls != 0U && d->calls > d->most_calls) {
        CHECK(d->calls == d->most_calls + 1U);
        return false;
    }
    for (uint32_t y = first_row; y < first_row + rows; ++y) {
        uint8_t *row = pixels + (y - first_row) * stride;
        for (uint32_t x = 0; x < d->rows.width; ++x) {
            const uint32_t noise = (x * 2654435761U ^ y * 40503U) * 2246822519U >> 28U;
            if (d->set != NULL) {
                const uint32_t i = (noise < 14U ? x / 9U * 7U + y / 11U : noise + x) % d->set_count;
                memcpy(row + (size_t)x * bytes, d->set + (size_t)i * bytes, bytes);
                continue;
            }
            for (uint32_t k = 0; k < bytes; ++k) {
                row[(size_t)x * bytes + (k ^ turn)] = (uint8_t)(x / 3U + y / 2U * k + noise);
            }
        }
    }
    d->next += rows;
    return true;
}

typedef struct bytes {
    uint8_t *at;
    size_t size, room;
    uint32_t calls, most_calls;
} bytes;

static bool add_bytes(void *context, const uint8_t *data, size_t size) {
    bytes *b = context;
    b->calls += 1U;
    if (b->most_calls != 0U && b->calls > b->most_calls) {
        CHECK(b->calls == b->most_calls + 1U);
        return false;
    }
    if (b->room - b->size < size) {
        b->room = (b->room + size) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    memcpy(b->at + b->size, data, size);
    b->size += size;
    return true;
}

static pagella_status write_drawn(drawn *d, uint32_t threads, bytes *b) {
    d->next = d->calls = 0;
    d->rows.read = draw_rows;
    d->rows.context = d;
    const pagella_options options = {.threads = threads, .is_read_often = d->is_read_often};
    return pagella_write_rows(&d->rows, &options, &(pagella_sink){add_bytes, b});
}

/* Every call may be the one that fails, and then nothing is asked for again. */
static void fail_somewhere(drawn *d, uint32_t sink_calls) {
    d->most_calls = 1U + any(d->calls);
    const uint32_t all = d->calls;
    bytes b = {0};
    CHECK(write_drawn(d, 1U + any(6), &b) == (all > d->most_calls ? PAGELLA_SOURCE_FAILED : PAGELLA_OK));
    d->most_calls = 0;
    b.size = b.calls = 0;
    b.most_calls = 1U + any(sink_calls);
    CHECK(write_drawn(d, 1U + any(6), &b) == (sink_calls > b.most_calls ? PAGELLA_SINK_FAILED : PAGELLA_OK));
    free(b.at);
}

static uint64_t go_through(uint64_t sum) {
    enum { SET = 300 };
    drawn d = {.rows = {.layout = (pagella_layout)any(LAYOUTS)}, .is_read_often = any(4) == 0U};
    const uint32_t bytes_each = bytes_of(d.rows.layout);
    const uint32_t is_long = any(3) == 0U;
    d.rows.width = 1U + any(is_long != 0U ? 2500 : 200);
    d.rows.height = is_long != 0U ? (9U << 20U) / (d.rows.width * bytes_each) + any(300) : 1U + any(300);
    static uint8_t set[SET * 8];
    for (size_t i = 0; i < sizeof set; ++i) {
        set[i ^ (looks[d.rows.layout].bits == 16U && !is_little())] = (uint8_t)any(256);
    }
    const uint32_t is_told = any(2);
    if (any(3) != 0U) {
        d.set = set;
        d.set_count = 1U + any(any(2) != 0U ? 16 : 256);
        d.rows.colours = is_told != 0U ? set : NULL;
        d.rows.colour_count = is_told != 0U ? d.set_count : 0U;
    }
    const uint32_t w = d.rows.width;
    const uint32_t h = d.rows.height;
    const size_t stride = (size_t)w * bytes_each;
    bytes a = {0};
    bytes b = {0};
    CHECK(write_drawn(&d, 1, &a) == PAGELLA_OK && write_drawn(&d, 2U + any(7), &b) == PAGELLA_OK);
    CHECK(d.next == h && a.size == b.size && memcmp(a.at, b.at, a.size) == 0);
    for (size_t i = 0; i < a.size; ++i) {
        sum = (sum ^ a.at[i]) * UINT64_C(0x100000001B3);
    }
    uint8_t *pixels = malloc(stride * h);
    CHECK(pixels != NULL);
    d.next = d.calls = 0;
    CHECK(draw_rows(&d, 0, h, pixels, stride));
    uint8_t *back = NULL;
    CHECK(pagella_read_new(a.at, a.size, NULL, d.rows.layout, &back, NULL) == PAGELLA_OK);
    const int has_x = strchr(looks[d.rows.layout].order, 'X') != NULL;
    for (size_t i = 0; i < stride * h; ++i) {
        CHECK((has_x && i % 4U == 3U) || back[i] == pixels[i]);
    }
    check_rows(a.at, a.size, &(pagella_options){.threads = 1U + any(6)}, d.rows.layout, PAGELLA_OK, back, stride);
    pagella_free(back);
    if (is_long == 0U) {
        const pagella_picture picture = {
            .pixels = pixels, .stride = stride, .width = w, .height = h, .layout = d.rows.layout};
        uint8_t *file = NULL;
        size_t size = 0;
        const pagella_options options = {.is_read_often = d.is_read_often};
        CHECK(pagella_write(&picture, &options, &file, &size) == PAGELLA_OK);
        CHECK(size == a.size && memcmp(file, a.at, size) == 0);
        pagella_free(file);
    }
    d.next = d.calls = 0;
    b.size = b.calls = 0;
    CHECK(write_drawn(&d, 1, &b) == PAGELLA_OK);
    fail_somewhere(&d, b.calls);
    free(pixels);
    free(a.at);
    free(b.at);
    return sum;
}

/* A colour that the caller did not name. */
static void miss_colours(void) {
    static uint8_t grey[256 * 4];
    for (uint32_t i = 0; i < 256U; ++i) {
        memset(grey + (size_t)i * 4U, (int)i, 3);
        grey[i * 4U + 3U] = 255;
    }
    static const uint8_t strange[8] = {1, 2, 3, 255, 9, 9, 9, 254};
    for (uint32_t count = 2; count <= 256U; count += 254U) { /* by index, and as grey */
        for (uint32_t i = 0; i < 3U; ++i) {
            drawn d = {.rows = {.width = 2000, .height = 1200, .layout = PAGELLA_RGBA}};
            d.rows.colours = grey;
            d.rows.colour_count = count;
            d.set = i < 2U ? strange + (size_t)i * 4U : grey;
            d.set_count = i < 2U ? 1U : count;
            bytes b = {0};
            CHECK(write_drawn(&d, 3, &b) == (i < 2U ? PAGELLA_BAD_ARGUMENT : PAGELLA_OK));
            free(b.at);
        }
    }
    drawn d = {.rows = {.width = 5, .height = 5, .colour_count = 1}};
    bytes b = {0};
    CHECK(write_drawn(&d, 1, &b) == PAGELLA_BAD_ARGUMENT);
    d.rows = (pagella_rows){.width = 5, .height = 5, .colours = grey, .colour_count = 257};
    CHECK(write_drawn(&d, 1, &b) == PAGELLA_BAD_ARGUMENT && b.at == NULL);
}

/* The first of two pixels everywhere, and the second one at the very end. */
typedef struct one_other {
    const uint8_t *set;
    uint32_t each, width, height;
} one_other;

static bool draw_one_other(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    const one_other *o = context;
    for (uint32_t y = 0; y < rows; ++y) {
        uint8_t *row = pixels + y * stride;
        for (uint32_t x = 0; x < (y == 0U ? o->width : 0U); ++x) {
            memcpy(row + (size_t)x * o->each, o->set, o->each);
        }
        memcpy(row, pixels, (size_t)o->width * o->each * (y != 0U));
        if (first_row + y + 1U == o->height) {
            memcpy(row + (size_t)(o->width - 1U) * o->each, o->set + o->each, o->each);
        }
    }
    return true;
}

/*
 * A long picture of one colour, whose last pixel differs from it in the lowest bit of a sample. It is refused or comes
 * back as it is, whatever the file leaves out.
 */
static void miss_samples(pagella_layout layout, const uint16_t rgba[4], uint32_t sample) {
    enum { WIDTH = 1500 };
    const uint32_t samples = samples_of(layout);
    const uint32_t each = bytes_of(layout);
    const uint32_t deep = looks[layout].bits == 16U;
    uint8_t set[2 * 8] = {0}; /* the colour that is named, and the other one */
    for (uint32_t i = 0; i < samples; ++i) {
        const char c = looks[layout].order[i];
        const uint16_t v = rgba[c == 'G' ? 1 : c == 'B' ? 2 : c == 'A' ? 3 : 0];
        const uint16_t other = v ^ (i == sample);
        set[i] = (uint8_t)(v >> 8U);
        set[each + i] = (uint8_t)(set[i] ^ (i == sample));
        if (deep != 0U) {
            memcpy(set + (size_t)i * 2U, &v, 2);
            memcpy(set + each + (size_t)i * 2U, &other, 2);
        }
    }
    const uint32_t height = (8U << 20U) / (WIDTH * each) + 2U;
    one_other o = {.set = set, .each = each, .width = WIDTH, .height = height};
    const pagella_rows rows = {.read = draw_one_other,
                               .context = &o,
                               .width = WIDTH,
                               .height = height,
                               .layout = layout,
                               .colours = set,
                               .colour_count = 1};
    const pagella_options options = {.threads = 1U + any(3), .is_read_often = any(16) == 0U};
    bytes b = {0};
    const pagella_status status = pagella_write_rows(&rows, &options, &(pagella_sink){add_bytes, &b});
    const int is_ignored = looks[layout].order[sample] == 'X';
    CHECK(status == PAGELLA_OK || (status == PAGELLA_BAD_ARGUMENT && !is_ignored));
    if (status == PAGELLA_OK && !is_ignored) {
        uint8_t *back = NULL;
        CHECK(pagella_read_new(b.at, b.size, NULL, layout, &back, NULL) == PAGELLA_OK);
        CHECK(memcmp(back, set, each) == 0);
        CHECK(memcmp(back + ((size_t)WIDTH * height - 1U) * each, set + each, each) == 0);
        pagella_free(back);
    }
    free(b.at);
}

static void miss_all_samples(uint32_t step) {
    /* What the file leaves out for these: low bytes and colours, low bytes, colours, nothing. */
    static const uint16_t colours[][4] = {{0x5555, 0x5555, 0x5555, 65535},
                                          {0x1111, 0x2222, 0x3333, 65535},
                                          {0x1234, 0x1234, 0x1234, 65535},
                                          {0x1234, 0x2345, 0x3456, 65535},
                                          {0x1111, 0x1111, 0x1111, 0x7777}};
    uint32_t round = 0;
    for (uint32_t layout = 0; layout < LAYOUTS; ++layout) {
        for (uint32_t i = 0; i < sizeof colours / sizeof *colours; ++i) {
            for (uint32_t sample = 0; sample < samples_of((pagella_layout)layout); ++sample) {
                if (round++ % step == 0U) {
                    miss_samples((pagella_layout)layout, colours[i], sample);
                }
            }
        }
    }
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 100;
    const uint32_t step = argc > 3 ? (uint32_t)atoi(argv[3]) : 1;
    uint64_t sum = UINT64_C(0xCBF29CE484222325);
    miss_colours();
    CHECK(step > 0U);
    miss_all_samples(step);
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 3U;
        any(2);
        sum = go_through(sum);
    }
    printf("%u pictures from %u in rows: all the same, sum %016" PRIx64 "\n", count, first, sum);
    return 0;
}
