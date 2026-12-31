/* moving first count [folder]: writes animations and plays them again, with the same pictures and times. Then it builds
 * others by hand, out of frames of libpng with every way to go from one to the next, and plays them beside a simple
 * drawing of what the standard says. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "check.h"
#include "chunks.h"
#include "layouts.h"
#include "pagella.h"
#include "sums.h"

enum {
    MOST_FRAMES = 24,
};

static uint64_t state;

static uint32_t any(uint32_t below) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407U;
    return (uint32_t)((state >> 33U) % below);
}

static void *get(size_t size) {
    void *p = calloc(size + 1U, 1);
    CHECK(p != NULL);
    return p;
}

/* A picture of red, green, blue and alpha that changes from frame to frame. */
typedef struct scene {
    uint32_t w, h, kind, colours, has_alpha;
    uint8_t set[400][4];
    uint8_t *now;
} scene;

static void put_pixel(scene *s, uint32_t x, uint32_t y, uint32_t i) {
    const uint8_t noise[4] = {(uint8_t)(x * 3U + any(9)), (uint8_t)(y * 2U + any(9)), (uint8_t)(x + y + i), 255};
    memcpy(s->now + ((size_t)y * s->w + x) * 4U, s->kind == 1U ? noise : s->set[i % s->colours], 4);
}

static void change(scene *s, int is_first) {
    if (is_first == 0 && any(7) == 0U) {
        return; /* the same once more */
    }
    if (is_first == 0 && any(9) == 0U) {
        s->kind = any(3);
        s->colours = 1U + any(any(2) != 0U ? 20 : 400);
    }
    for (uint32_t part = 0; part < 1U + any(3); ++part) {
        const uint32_t w = is_first != 0 || any(12) == 0U ? s->w : 1U + any(s->w);
        const uint32_t h = is_first != 0 || any(12) == 0U ? s->h : 1U + any(s->h);
        const uint32_t left = any(s->w - w + 1U);
        const uint32_t top = any(s->h - h + 1U);
        const uint32_t step = 1U + any(9);
        const uint32_t sparse = is_first != 0 ? 1U : 1U + any(6);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                if (sparse == 1U || (x / 3U + y / 3U) % sparse == 0U) {
                    put_pixel(s, left + x, top + y, x / step + y / step * 5U);
                }
            }
        }
    }
}

static void start_scene(scene *s) {
    const uint32_t most = any(12) == 0U ? 700 : any(2) != 0U ? 90 : 14;
    *s = (scene){.w = 1U + any(most), .h = 1U + any(most), .kind = any(3), .has_alpha = any(3) == 0U};
    s->colours = 1U + any(any(2) != 0U ? 14 : 400);
    for (uint32_t i = 0; i < 400U; ++i) {
        const uint8_t made[4] = {(uint8_t)any(256), (uint8_t)any(256), (uint8_t)any(256),
                                 s->has_alpha != 0U && any(2) != 0U ? (uint8_t)(any(3) * 127U) : 255U};
        memcpy(s->set[i], made, 4);
    }
    if (any(4) == 0U) { /* the colour that the writer thinks nobody has */
        memcpy(s->set[any(s->colours)], (const uint8_t[4]){1, 254, 3, 255}, 4);
    }
    s->now = get((size_t)s->w * s->h * 4U);
    change(s, 1);
}

typedef struct story {
    uint32_t count;
    uint8_t *pictures[MOST_FRAMES];
    uint32_t times[MOST_FRAMES];
} story;

/* Red, green, blue and alpha in one of the layouts of 8 bits that hold them. */
static void write_in_layout(const uint8_t *rgba, size_t pixels, pagella_layout layout, uint8_t *to) {
    const char *order = looks[layout].order;
    const uint32_t samples = samples_of(layout);
    for (size_t i = 0; i < pixels; ++i) {
        for (uint32_t k = 0; k < samples; ++k) {
            const char c = order[k];
            to[i * samples + k] = c == 'X' ? 77U : rgba[i * 4U + (c == 'R' ? 0U : c == 'G' ? 1U : c == 'B' ? 2U : 3U)];
        }
    }
}

static void keep_file(const char *folder, uint32_t n, const char *name, const uint8_t *file, size_t size) {
    if (folder != NULL) {
        char path[4096];
        (void)snprintf(path, sizeof path, "%s/%u%s.png", folder, n, name);
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL && fwrite(file, 1, size, f) == size && fclose(f) == 0);
    }
}

/* Plays a file in another layout, and compares it with a story whose repeated pictures are one. */
static void compare(const story *s, const uint8_t *file, size_t size, uint32_t w, uint32_t h) {
    static const pagella_layout ways[] = {PAGELLA_RGBA, PAGELLA_BGRA, PAGELLA_RGB, PAGELLA_RGBA16, PAGELLA_BGRX};
    const pagella_layout layout = ways[any(5)];
    const size_t stride = (size_t)w * bytes_of(layout) + any(3);
    uint8_t *pixels = get(stride * h);
    pagella_player *player = NULL;
    CHECK(pagella_player_open(file, size, NULL, layout, &player) == PAGELLA_OK);
    uint64_t start = 0;
    uint64_t shown_until = 0;
    pagella_shown shown = {0};
    for (uint32_t i = 0; i < s->count; ++i) {
        /* Long times make several frames of one picture, and the same picture twice makes one of two. */
        while (shown_until <= start && !shown.is_end) {
            CHECK(pagella_player_next(player, pixels, stride, &shown) == PAGELLA_OK);
            CHECK(shown.start == shown_until);
            shown_until += shown.milliseconds;
        }
        start += s->times[i];
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t *c = s->pictures[i] + ((size_t)y * w + x) * 4U;
                const uint16_t rgba[4] = {c[0], c[1], c[2], c[3]};
                CHECK(holds(layout, pixels + y * stride + (size_t)x * bytes_of(layout), rgba, 8));
            }
        }
    }
    while (!shown.is_end) {
        CHECK(pagella_player_next(player, pixels, stride, &shown) == PAGELLA_OK);
        shown_until += shown.is_end ? 0U : shown.milliseconds;
    }
    CHECK(shown.start == start && shown_until == start);
    pagella_player_close(player);
    free(pixels);
}

static uint64_t write_and_play(uint32_t n, const char *folder, uint64_t sum) {
    scene s;
    start_scene(&s);
    const pagella_layout layout =
        s.has_alpha != 0U ? (any(2) != 0U ? PAGELLA_RGBA : PAGELLA_BGRA) : (pagella_layout)any(PAGELLA_BGR + 1);
    const pagella_animation animation = {.width = s.w, .height = s.h, .loops = any(3)};
    pagella_animation_writer *writers[2] = {NULL, NULL};
    const bool is_read_often = any(4) == 0U;
    for (uint32_t i = 0; i < 2U; ++i) { /* with one thread and with more */
        const pagella_options options = {.threads = 1U + i * (1U + any(6)), .is_read_often = is_read_often};
        CHECK(pagella_animation_writer_open(&animation, &options, &writers[i]) == PAGELLA_OK);
    }
    story t = {.count = 1U + any(any(2) != 0U ? 5 : MOST_FRAMES)};
    const size_t stride = (size_t)s.w * bytes_of(layout);
    uint8_t *given = get(stride * s.h);
    for (uint32_t i = 0; i < t.count; ++i) {
        if (i > 0U) {
            change(&s, 0);
        }
        t.pictures[i] = get((size_t)s.w * s.h * 4U);
        memcpy(t.pictures[i], s.now, (size_t)s.w * s.h * 4U);
        t.times[i] = 1U + (any(9) == 0U ? any(100000000) : any(9) == 0U ? 1000U * any(100000) : any(200));
        write_in_layout(s.now, (size_t)s.w * s.h, layout, given);
        const pagella_picture picture = {
            .pixels = given, .stride = stride, .width = s.w, .height = s.h, .layout = layout};
        CHECK(pagella_animation_writer_add(writers[0], &picture, t.times[i]) == PAGELLA_OK);
        CHECK(pagella_animation_writer_add(writers[1], &picture, t.times[i]) == PAGELLA_OK);
    }
    uint8_t *files[2] = {NULL, NULL};
    size_t sizes[2] = {0, 0};
    for (uint32_t i = 0; i < 2U; ++i) {
        CHECK(pagella_animation_writer_finish(writers[i], &files[i], &sizes[i]) == PAGELLA_OK);
        pagella_animation_writer_close(writers[i]);
    }
    CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
    for (size_t i = 0; i < sizes[0]; ++i) {
        sum = (sum ^ files[0][i]) * UINT64_C(0x100000001B3);
    }
    pagella_info info;
    CHECK(pagella_read_info(files[0], sizes[0], &info) == PAGELLA_OK);
    CHECK(info.is_animation && info.loops == animation.loops && info.width == s.w && info.height == s.h);
    compare(&t, files[0], sizes[0], s.w, s.h);
    uint8_t *still = NULL; /* what programs show that know no animations */
    CHECK(pagella_read_new(files[0], sizes[0], NULL, PAGELLA_RGBA, &still, NULL) == PAGELLA_OK);
    CHECK(memcmp(still, t.pictures[0], (size_t)s.w * s.h * 4U) == 0);
    pagella_free(still);
    keep_file(folder, n, "-written", files[0], sizes[0]);
    pagella_free(files[0]);
    pagella_free(files[1]);
    for (uint32_t i = 0; i < t.count; ++i) {
        free(t.pictures[i]);
    }
    free(given);
    free(s.now);
    return sum;
}

typedef struct bytes {
    uint8_t *at;
    size_t size, room;
} bytes;

static void add(bytes *b, const void *data, size_t size) {
    if (b->room - b->size < size) {
        b->room = (b->room + size) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    memcpy(b->at + b->size, data, size);
    b->size += size;
}

static void put(uint8_t *p, uint32_t v) {
    for (uint32_t k = 0; k < 4U; ++k) {
        p[k] = (uint8_t)(v >> (24U - 8U * k));
    }
}

static void add_chunk(bytes *b, const char *name, const uint8_t *data, size_t size, const uint32_t *number) {
    uint8_t *chunk = get(size + 16U);
    const size_t front = number != NULL ? 4U : 0U;
    put(chunk, (uint32_t)(size + front));
    memcpy(chunk + 4, name, 4);
    if (number != NULL) {
        put(chunk + 8, *number);
    }
    memcpy(chunk + 8U + front, data, size);
    put(chunk + 8U + front + size, pag_crc(0, chunk + 4, size + front + 4U));
    add(b, chunk, size + front + 12U);
    free(chunk);
}

static void add_theirs(png_structp png, png_bytep data, size_t size) {
    add(png_get_io_ptr(png), data, size);
}

static void flush_nothing(png_structp png) {
    (void)png;
}

/* One frame as a file of its own, in red, green, blue and alpha of 8 or 16 bits. */
static bytes write_theirs(uint8_t *pixels, uint32_t w, uint32_t h, int bits, int way) {
    bytes b = {0};
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    CHECK(png != NULL && info != NULL && setjmp(png_jmpbuf(png)) == 0);
    png_set_write_fn(png, &b, add_theirs, flush_nothing);
    png_set_IHDR(png, info, w, h, bits, PNG_COLOR_TYPE_RGB_ALPHA, way, 0, 0);
    png_set_compression_buffer_size(png, 200);
    png_write_info(png, info);
    const int passes = png_set_interlace_handling(png);
    for (int pass = 0; pass < passes; ++pass) {
        for (uint32_t y = 0; y < h; ++y) {
            png_write_row(png, pixels + (size_t)y * w * 4U * (uint32_t)bits / 8U);
        }
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    return b;
}

/* What the standard says, a sample at a time and with fractions. */
static void draw_over(uint16_t *to, const uint16_t *from, double most) {
    const double a = from[3] / most;
    const double b = to[3] / most * (1.0 - a);
    if (from[3] == 0U) {
        return;
    }
    for (uint32_t k = 0; k < 3U; ++k) {
        to[k] = (uint16_t)((from[k] * a + to[k] * b) / (a + b) + 0.5);
    }
    to[3] = (uint16_t)((a + b) * most + 0.5);
}

/* Fractions may fall on the other side of a half. */
static int is_near(const uint16_t *a, const uint16_t *b) {
    int far = 0;
    for (uint32_t k = 0; k < 4U; ++k) {
        far |= abs((int)a[k] - (int)b[k]) > 1;
    }
    return far == 0;
}

typedef struct model {
    uint32_t w, h, bits;
    uint16_t *canvas, *kept;
} model;

static void check_canvas(const model *m, const uint8_t *pixels) {
    for (size_t i = 0; i < (size_t)m->w * m->h; ++i) {
        uint16_t c[4] = {pixels[i * 4U], pixels[i * 4U + 1U], pixels[i * 4U + 2U], pixels[i * 4U + 3U]};
        if (m->bits == 16U) {
            memcpy(c, pixels + i * 8U, 8);
        }
        CHECK(is_near(c, m->canvas + i * 4U));
    }
    for (size_t i = 0; i < (size_t)m->w * m->h; ++i) { /* go on from the same, so that nothing adds up */
        for (uint32_t k = 0; k < 4U; ++k) {
            uint16_t v = pixels[i * 4U + k];
            if (m->bits == 16U) {
                memcpy(&v, pixels + i * 8U + (size_t)k * 2U, 2);
            }
            m->canvas[i * 4U + k] = v;
        }
    }
}

typedef struct frame {
    uint32_t left, top, w, h, dispose, blend, time, per_second;
    uint16_t *pixels;
} frame;

static frame draw_frame(const model *m, int is_first) {
    frame f = {.dispose = any(3), .blend = any(2), .time = any(300), .per_second = any(4) * 30U};
    f.w = is_first != 0 ? m->w : 1U + any(m->w);
    f.h = is_first != 0 ? m->h : 1U + any(m->h);
    f.left = any(m->w - f.w + 1U);
    f.top = any(m->h - f.h + 1U);
    f.pixels = get((size_t)f.w * f.h * 8U);
    const uint32_t most = m->bits == 16U ? 65535U : 255U;
    for (size_t i = 0; i < (size_t)f.w * f.h; ++i) {
        const uint32_t alpha = any(3) * (most / 2U + 1U);
        f.pixels[i * 4U] = (uint16_t)any(most + 1U);
        f.pixels[i * 4U + 1U] = (uint16_t)(i % 200U);
        f.pixels[i * 4U + 2U] = (uint16_t)most;
        f.pixels[i * 4U + 3U] = (uint16_t)(alpha < most ? alpha : most);
    }
    return f;
}

static void add_frame(bytes *b, const model *m, const frame *f, uint32_t *number, int is_still, int way) {
    uint8_t control[22] = {0};
    put(control, f->w);
    put(control + 4, f->h);
    put(control + 8, f->left);
    put(control + 12, f->top);
    control[16] = (uint8_t)(f->time >> 8U);
    control[17] = (uint8_t)f->time;
    control[19] = (uint8_t)f->per_second;
    control[20] = (uint8_t)f->dispose;
    control[21] = (uint8_t)f->blend;
    add_chunk(b, "fcTL", control, sizeof control, number);
    *number += 1U;
    uint8_t *raw = get((size_t)f->w * f->h * 8U);
    for (size_t i = 0; i < (size_t)f->w * f->h * 4U; ++i) {
        if (m->bits == 16U) {
            raw[i * 2U] = (uint8_t)(f->pixels[i] >> 8U);
            raw[i * 2U + 1U] = (uint8_t)f->pixels[i];
        } else {
            raw[i] = (uint8_t)f->pixels[i];
        }
    }
    bytes file = write_theirs(raw, f->w, f->h, (int)m->bits, way);
    for (size_t at = 8; at < file.size;) {
        const size_t length = (size_t)file.at[at + 1U] << 16U | (size_t)file.at[at + 2U] << 8U | file.at[at + 3U];
        if (memcmp(file.at + at + 4U, "IDAT", 4) == 0) {
            add_chunk(b, is_still != 0 ? "IDAT" : "fdAT", file.at + at + 8U, length, is_still != 0 ? NULL : number);
            *number += is_still != 0 ? 0U : 1U;
            if (is_still == 0 && any(5) == 0U) { /* others may stand between them */
                add_chunk(b, "tEXt", (const uint8_t *)"a\0b", 3, NULL);
            }
        }
        at += length + 12U;
    }
    free(file.at);
    free(raw);
}

static void draw_on(model *m, const frame *f) {
    for (uint32_t y = 0; y < f->h; ++y) {
        for (uint32_t x = 0; x < f->w; ++x) {
            uint16_t *to = m->canvas + ((size_t)(f->top + y) * m->w + f->left + x) * 4U;
            const uint16_t *from = f->pixels + ((size_t)y * f->w + x) * 4U;
            if (f->blend == 0U) {
                memcpy(to, from, 8);
            } else {
                draw_over(to, from, m->bits == 16U ? 65535.0 : 255.0);
            }
        }
    }
}

static void dispose_of(model *m, const frame *f) {
    for (uint32_t y = 0; y < f->h && f->dispose == 1U; ++y) {
        memset(m->canvas + ((size_t)(f->top + y) * m->w + f->left) * 4U, 0, (size_t)f->w * 8U);
    }
    if (f->dispose == 2U) {
        memcpy(m->canvas, m->kept, (size_t)m->w * m->h * 8U);
    }
}

static void build_and_play(uint32_t n, const char *folder) {
    model m = {.w = 1U + any(40), .h = 1U + any(40), .bits = any(3) == 0U ? 16 : 8};
    m.canvas = get((size_t)m.w * m.h * 8U);
    m.kept = get((size_t)m.w * m.h * 8U);
    const uint32_t count = 1U + any(9);
    const int is_apart = any(4) == 0U; /* the still picture is none of the frames */
    const int way = any(4) == 0U ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE;
    bytes b = {0};
    uint8_t head[13] = {0};
    put(head, m.w);
    put(head + 4, m.h);
    head[8] = (uint8_t)m.bits;
    head[9] = PNG_COLOR_TYPE_RGB_ALPHA;
    head[12] = (uint8_t)way;
    uint8_t control[8];
    put(control, count);
    put(control + 4, 7);
    add(&b, "\x89PNG\r\n\x1A\n", 8);
    add_chunk(&b, "IHDR", head, sizeof head, NULL);
    add_chunk(&b, "acTL", control, sizeof control, NULL);
    uint32_t number = 0;
    frame frames[10];
    if (is_apart != 0) {
        const frame still = draw_frame(&m, 1);
        bytes other = {0};
        uint32_t none = 0;
        add_frame(&other, &m, &still, &none, 1, way);
        add(&b, other.at + 38, other.size - 38U); /* without what says that it is a frame */
        free(other.at);
        free(still.pixels);
    }
    for (uint32_t i = 0; i < count; ++i) {
        frames[i] = draw_frame(&m, i == 0U && is_apart == 0);
        add_frame(&b, &m, &frames[i], &number, i == 0U && is_apart == 0, way);
    }
    add_chunk(&b, "IEND", control, 0, NULL);
    keep_file(folder, n, "-built", b.at, b.size);
    pagella_player *player = NULL;
    const pagella_layout layout = m.bits == 16U ? PAGELLA_RGBA16 : PAGELLA_RGBA;
    const size_t stride = (size_t)m.w * bytes_of(layout);
    uint8_t *pixels = get(stride * m.h);
    CHECK(pagella_player_open(b.at, b.size, NULL, layout, &player) == PAGELLA_OK);
    double time = 0;
    pagella_shown shown;
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(pagella_player_next(player, pixels, stride, &shown) == PAGELLA_OK && !shown.is_end);
        CHECK(shown.start == (uint64_t)(time + 0.5) || shown.start == (uint64_t)(time + 0.4999));
        time += frames[i].time * 1000.0 / (frames[i].per_second != 0U ? frames[i].per_second : 100U);
        memcpy(m.kept, m.canvas, (size_t)m.w * m.h * 8U);
        draw_on(&m, &frames[i]);
        check_canvas(&m, pixels);
        frames[i].dispose = i == 0U && frames[i].dispose == 2U ? 1U : frames[i].dispose;
        dispose_of(&m, &frames[i]);
        free(frames[i].pixels);
    }
    CHECK(pagella_player_next(player, pixels, stride, &shown) == PAGELLA_OK && shown.is_end);
    pagella_player_close(player);
    free(pixels);
    free(b.at);
    free(m.canvas);
    free(m.kept);
}

static void refuse(void) {
    static const uint8_t pixels[64];
    pagella_animation_writer *w = NULL;
    uint8_t *file = NULL;
    size_t size = 0;
    pagella_picture p = {.pixels = pixels, .stride = 8, .width = 2, .height = 2, .layout = PAGELLA_RGBA};
    CHECK(pagella_animation_writer_open(&(pagella_animation){0, 2, 0}, NULL, &w) == PAGELLA_BAD_ARGUMENT);
    CHECK(pagella_animation_writer_open(&(pagella_animation){2, 2, 1U << 31U}, NULL, &w) == PAGELLA_BAD_ARGUMENT);
    CHECK(pagella_animation_writer_open(&(pagella_animation){2, 2, 0}, NULL, &w) == PAGELLA_OK);
    CHECK(pagella_animation_writer_finish(w, &file, &size) == PAGELLA_BAD_ARGUMENT);
    p.width = 1;
    CHECK(pagella_animation_writer_add(w, &p, 1) == PAGELLA_BAD_ARGUMENT);
    p.width = 2;
    p.layout = PAGELLA_GREY16;
    CHECK(pagella_animation_writer_add(w, &p, 1) == PAGELLA_BAD_ARGUMENT);
    p.layout = PAGELLA_RGBA;
    CHECK(pagella_animation_writer_add(w, &p, 1) == PAGELLA_OK); /* a wrong argument does no harm */
    CHECK(pagella_animation_writer_finish(w, &file, &size) == PAGELLA_OK);
    CHECK(pagella_animation_writer_add(w, &p, 1) == PAGELLA_BAD_ARGUMENT);
    pagella_animation_writer_close(w);
    pagella_animation_writer_close(NULL);
    pagella_player_close(NULL);
    pagella_free(file);
}

/* A second frame whose pixels stand in a chunk for the first one, and that wants the place back as it was. */
static void refuse_second_pixels(void) {
    uint8_t pixels[16] = {1, 2, 3, 255};
    const pagella_picture picture = {.pixels = pixels, .stride = 8, .width = 2, .height = 2, .layout = PAGELLA_RGBA};
    uint8_t *still = NULL;
    size_t size = 0;
    CHECK(pagella_write(&picture, NULL, &still, &size) == PAGELLA_OK);
    size_t at = 33;
    while (memcmp(still + at + 4, "IDAT", 4) != 0) {
        at += pag_number(still + at) + 12U;
    }
    const size_t front = at;
    const size_t length = pag_number(still + at) + 12U;
    bytes b = {0};
    add(&b, still, front);
    add_chunk(&b, "acTL", (const uint8_t[8]){[3] = 2}, 8, NULL);
    uint8_t frame_chunk[22] = {[3] = 2, [7] = 2, [17] = 1, [20] = 2};
    for (uint32_t n = 0; n < 2U; ++n) {
        add_chunk(&b, "fcTL", frame_chunk, sizeof frame_chunk, &n);
        add(&b, still + at, length);
    }
    add(&b, still + size - 12U, 12);
    pagella_player *player = NULL;
    pagella_shown shown;
    CHECK(pagella_player_open(b.at, b.size, NULL, PAGELLA_RGBA, &player) == PAGELLA_OK);
    CHECK(pagella_player_next(player, pixels, 8, &shown) == PAGELLA_OK);
    CHECK(pagella_player_next(player, pixels, 8, &shown) == PAGELLA_DAMAGED);
    pagella_player_close(player);
    pagella_free(still);
    free(b.at);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 300;
    uint64_t sum = UINT64_C(0xCBF29CE484222325);
    refuse();
    refuse_second_pixels();
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 11U;
        any(2);
        sum = write_and_play(n, argc > 3 ? argv[3] : NULL, sum);
        build_and_play(n, argc > 3 ? argv[3] : NULL);
    }
    printf("%u animations from %u: all the same, sum %016" PRIx64 "\n", count, first, sum);
    return 0;
}
