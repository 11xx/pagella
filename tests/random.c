/* random first count [folder]: writes random pictures, and reads them back with libpng and with this library. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "pagella.h"
#include "rows_sink.h"

#include "theirs.h"

static uint64_t state;
static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

static void draw(uint8_t *p, uint32_t w, uint32_t h, uint32_t n) {
    uint32_t kind = any(7);
    uint32_t colours = 1U + any(any(2) != 0U ? 20 : 400);
    uint8_t (*set)[4] = malloc(sizeof *set * colours);
    for (uint32_t c = 0; c < colours; ++c) {
        for (uint32_t k = 0; k < 4U; ++k) {
            set[c][k] = (uint8_t)any(256);
        }
        if (any(3) != 0U) {
            set[c][3] = 255;
        }
    }
    uint32_t cell = 1U + any(12);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *q = p + ((size_t)y * w + x) * n;
            const uint8_t *c = set[any(colours)];
            uint8_t made[4] = {c[0], c[1], c[2], c[3]};
            switch (kind) {
            case 0:
                break;
            case 1:
                memcpy(made, set[(x / cell + y / cell * 7U) % colours], 4);
                break;
            case 2:
                memcpy(made, set[any(20) == 0U ? any(colours) : 0U], 4);
                break;
            case 3: /* slopes with a little noise */
                made[0] = (uint8_t)(x * 2U + any(3));
                made[1] = (uint8_t)(x + y + any(3));
                made[2] = (uint8_t)(y * 3U + any(3));
                break;
            case 4: /* half slopes, half cells */
                if (x > w / 2U) {
                    made[0] = (uint8_t)(x + any(4));
                    made[1] = (uint8_t)(y + any(4));
                    made[2] = (uint8_t)(x + y);
                } else {
                    memcpy(made, set[(x / cell) % colours], 4);
                }
                break;
            case 5: /* repeats from further up */
                if (y > cell && any(50) != 0U) {
                    memcpy(made, q - (size_t)cell * w * n, n);
                }
                break;
            default:
                memcpy(made, set[(x % 9U * (y % 11U)) % colours], 4);
                break;
            }
            memcpy(q, made, n);
        }
    }
    free(set);
}

/* Makes a picture grey with alpha, or gives it one clear colour, which now and then has a full pixel as well. */
static void change_alpha(uint8_t *p, size_t pixels) {
    const uint32_t way = any(4);
    const uint8_t clear[4] = {(uint8_t)any(256), (uint8_t)any(256), (uint8_t)any(256), 0};
    const size_t full = (any(3) == 0U) ? any((uint32_t)pixels) : pixels;
    for (size_t i = 0; way < 2U && i < pixels; ++i, p += 4) {
        if (way == 0U) {
            p[1] = p[0];
            p[2] = p[0];
        } else {
            p[3] = 255;
            memcpy(p, clear, (i == full) ? 3U : (p[0] % 4U == 0U) ? 4U : 0U);
        }
    }
}

/* Whether the same picture with blue first gives the same file. */
static int writes_same(const pagella_picture *rgba, bool is_read_often, const uint8_t *file, size_t size) {
    const size_t bytes = rgba->stride * rgba->height;
    uint8_t *p = malloc(bytes);
    memcpy(p, rgba->pixels, bytes);
    for (size_t i = 0; i < bytes; i += 4U) {
        const uint8_t red = p[i];
        p[i] = p[i + 2U];
        p[i + 2U] = red;
    }
    pagella_picture bgra = *rgba;
    bgra.pixels = p;
    bgra.layout = PAGELLA_BGRA;
    uint8_t *other = NULL;
    size_t other_size = 0;
    pagella_write(&bgra, &(pagella_options){.threads = 1, .is_read_often = is_read_often}, &other, &other_size);
    const int same = size == other_size && memcmp(file, other, size) == 0;
    pagella_free(other);
    free(p);
    return same;
}

/* Whether this library reads the same pixels as libpng, in a layout and a stride of its choice. */
static int reads_same(const uint8_t *file, size_t size, uint32_t threads) {
    uint32_t w = 0;
    uint32_t h = 0;
    uint8_t *theirs = read_theirs(file, size, 4, &w, &h);
    if (theirs == NULL) {
        return 0;
    }
    pagella_layout layout = (pagella_layout)any(6);
    uint32_t bytes = layout == PAGELLA_RGB || layout == PAGELLA_BGR ? 3U : 4U;
    int is_blue_first = layout >= PAGELLA_BGRA;
    int has_alpha = layout == PAGELLA_RGBA || layout == PAGELLA_BGRA;
    size_t stride = (size_t)w * bytes + (any(2) != 0U ? 0U : any(9));
    uint8_t *mine = malloc(stride * (h - 1U) + (size_t)w * bytes);
    int same = pagella_read(file, size, &(pagella_options){.threads = threads}, layout, mine, stride) == PAGELLA_OK;
    for (uint32_t y = 0; same && y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t *a = theirs + ((size_t)y * w + x) * 4U;
            const uint8_t *b = mine + (size_t)y * stride + (size_t)x * bytes;
            same = same && a[0] == b[is_blue_first ? 2 : 0] && a[1] == b[1] && a[2] == b[is_blue_first ? 0 : 2] &&
                   (bytes == 3U || b[3] == (has_alpha ? a[3] : 255));
        }
    }
    check_rows(file, size, &(pagella_options){.threads = threads}, layout, same ? PAGELLA_OK : PAGELLA_DAMAGED, mine,
               stride);
    free(mine);
    free(theirs);
    return same;
}

/* Sums up all files, so that builds can be compared by what they print. */
static uint64_t sum_up(uint64_t sum, const uint8_t *file, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        sum = (sum ^ file[i]) * UINT64_C(0x100000001B3);
    }
    return sum;
}

int main(int argc, char **argv) {
    uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 1000;
    uint64_t sum = UINT64_C(0xCBF29CE484222325);
    for (uint32_t s = first; s < first + count; ++s) {
        state = s * UINT64_C(0x9E3779B97F4A7C15) + 1U;
        any(2);
        uint32_t most = any(40) == 0U ? 3000 : any(8) == 0U ? 700 : any(2) != 0U ? 90 : 12;
        uint32_t w = 1U + any(most);
        uint32_t h = 1U + any(most);
        if (any(300) == 0U) {
            w = 40000;
            h = 1U + any(9);
        } else if (any(300) == 0U) {
            h = 40000;
            w = 1U + any(9);
        }
        uint32_t n = 3U + any(2);
        size_t bytes = (size_t)w * h * n;
        uint8_t *p = malloc(bytes);
        draw(p, w, h, n);
        if (n == 4U) {
            change_alpha(p, (size_t)w * h);
        }
        size_t size = 0;
        pagella_picture picture = {.pixels = p, .stride = (size_t)w * n, .width = w, .height = h};
        picture.layout = n == 4U ? PAGELLA_RGBA : PAGELLA_RGB;
        uint8_t *file = NULL;
        uint8_t *other = NULL;
        size_t other_size = 0;
        const bool is_read_often = s % 3U == 1U;
        const uint32_t threads = 2U + any(7);
        pagella_write(&picture, &(pagella_options){.threads = 1, .is_read_often = is_read_often}, &file, &size);
        pagella_write(&picture, &(pagella_options){.threads = threads, .is_read_often = is_read_often}, &other,
                      &other_size);
        if (size != other_size || memcmp(file, other, size) != 0) {
            printf("picture %u: %ux%ux%u: depends on threads\n", s, w, h, n);
            return 1;
        }
        pagella_free(other);
        if (n == 4U && s % 4U == 0U && !writes_same(&picture, is_read_often, file, size)) {
            printf("picture %u: %ux%ux%u: depends on the layout\n", s, w, h, n);
            return 1;
        }
        sum = sum_up(sum, file, size);
        uint32_t rw = 0;
        uint32_t rh = 0;
        uint8_t *back = read_theirs(file, size, n, &rw, &rh);
        if (back == NULL || rw != w || rh != h || memcmp(back, p, bytes) != 0) {
            printf("picture %u: %ux%ux%u %s\n", s, w, h, n, back == NULL ? "unreadable" : "wrong");
            return 1;
        }
        if (!reads_same(file, size, 1) || !reads_same(file, size, 2U + any(7))) {
            printf("picture %u: %ux%ux%u: read wrongly\n", s, w, h, n);
            return 1;
        }
        if (argc > 3) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%u.png", argv[3], s);
            FILE *f = fopen(path, "wb");
            fwrite(file, 1, size, f);
            fclose(f);
            snprintf(path, sizeof path, "%s/%u.%s", argv[3], s, n == 4U ? "rgba" : "rgb24");
            f = fopen(path, "wb");
            fwrite(p, 1, bytes, f);
            fclose(f);
        }
        free(back);
        free(file);
        free(p);
    }
    printf("%u pictures from %u: all the same, sum %016" PRIx64 "\n", count, first, sum);
    return 0;
}
