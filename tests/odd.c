/* odd first count [folder]: files that follow the texts of PNG, zlib and deflate in ways that few programs write, and
 * the same with small lies. libpng has to give the same pixels, with or without a warning, or refuse them too, and so
 * do several threads. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <zlib.h>

#include "chunks.h"
#include "layouts.h"
#include "odd_stream.h"
#include "pagella.h"
#include "rows_sink.h"
#include "sums.h"

enum {
    MOST_PARTS = 40,
    BREAKS = 6,
};

typedef struct bytes {
    uint8_t *at;
    size_t size, room, read;
} bytes;

/* What a file is going to be. */
typedef struct plan {
    uint32_t w, h, bits, kind, passes;
    size_t row; /* with its filter */
    uint32_t parts; /* that can be read by themselves, or 1 */
    uint32_t part_rows;
    uint32_t lie; /* the promise that one of them breaks, or 0 */
    size_t begin[MOST_PARTS + 1]; /* of each part, in the stream */
} plan;

static size_t bytes_of_row(const plan *p, uint32_t width) {
    static const uint8_t samples[7] = {1, 0, 3, 1, 2, 0, 4};
    return (size_t)(((uint64_t)width * samples[p->kind] * p->bits + 7U) / 8U + 1U);
}

/* Marks the filters of all rows, and returns how many bytes there are. */
static size_t mark_rows(const plan *p, uint8_t *most) {
    static const uint8_t grid[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                       {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    size_t at = 0;
    for (uint32_t pass = 0; pass < p->passes; ++pass) {
        const uint8_t *g = grid[pass];
        const uint32_t w = (p->passes == 1U) ? p->w : (p->w + g[2] - 1U - g[0]) / g[2];
        const uint32_t h = (p->passes == 1U) ? p->h : (p->h + g[3] - 1U - g[1]) / g[3];
        const size_t row = bytes_of_row(p, w);
        for (uint32_t y = 0; w != 0U && y < h; ++y, at += row) {
            if (most != NULL) {
                memset(most + at, 255, row);
                most[at] = 4;
            }
        }
    }
    return at;
}

static plan make_plan(void) {
    static const uint32_t kinds[5] = {0, 2, 3, 4, 6};
    plan p = {.kind = kinds[any(5)], .passes = any(3) == 0U ? 7 : 1, .parts = 1};
    p.bits = (p.kind == 0U) ? 1U << any(5) : (p.kind == 3U) ? 1U << any(4) : 8U << any(2);
    p.bits = (any(2) == 0U) ? 8 : p.bits;
    const uint32_t most = any(12) == 0U ? 1500 : any(4) == 0U ? 250 : any(2) != 0U ? 40 : 9;
    p.w = 1U + any(most);
    p.h = 1U + any(any(9) == 0U ? 3000 : most);
    p.row = bytes_of_row(&p, p.w);
    const size_t room = any(16) == 0U ? 1500000 : 100000;
    p.h = (p.h < room / p.row) ? p.h : (uint32_t)(room / p.row) + 1U;
    if (p.passes == 1U && p.h > 1U && any(2) == 0U) {
        const uint32_t least = (p.h - 1U) / MOST_PARTS + 1U;
        p.part_rows = least + any(p.h - least);
        p.part_rows = (any(2) == 0U) ? least + p.part_rows % (least + 30U) : p.part_rows;
        p.part_rows = (p.part_rows < p.h) ? p.part_rows : p.h - 1U;
        p.parts = (p.h - 1U) / p.part_rows + 1U;
        p.lie = (any(2) == 0U) ? 1U + any(5) : 0U;
    }
    return p;
}

/* The stream of all pixels, in parts if there are some. */
static odd make_stream(plan *p) {
    odd o = {.size = mark_rows(p, NULL)};
    o.raw = malloc(o.size);
    o.most = malloc(o.size);
    CHECK(o.raw != NULL && o.most != NULL);
    (void)mark_rows(p, o.most);
    const uint32_t head = (any(8U) << 12U | 0x800U | any(4) << 6U);
    put_bits(&o, head >> 8U, 8);
    put_bits(&o, head + 31U - head % 31U, 8);
    const uint32_t liar = any(p->parts);
    for (uint32_t i = 0; i < p->parts; ++i) {
        const uint32_t lie = (i == liar) ? p->lie : 0U;
        o.stop = (i + 1U == p->parts) ? o.size : (size_t)(i + 1U) * p->part_rows * p->row;
        o.floor = (lie == 1U) ? 0U : o.at;
        p->begin[i] = (i == 0U) ? 0U : o.out_size;
        o.most[o.at] = (i == 0U || lie == 2U) ? 4 : 1;
        for (size_t left = o.stop; o.at < left;) {
            put_block(&o, 1U + any(any(3) == 0U ? 100000 : 3000), 0);
        }
        if (i + 1U < p->parts && lie != 3U) {
            put_bits(&o, 0, 3);
            put_bits(&o, 0, (8U - o.count) & 7U);
            put_bits(&o, 0xFFFF0000U, 32);
        }
    }
    while (any(4) == 0U) {
        put_block(&o, 0, 0); /* an empty one */
    }
    put_block(&o, 0, 1);
    put_bits(&o, 0, (8U - o.count) & 7U);
    p->begin[p->parts] = o.out_size;
    const uint32_t adler = pag_adler(1, o.raw, o.size);
    for (uint32_t i = 0; i < 4U; ++i) {
        put_bits(&o, adler >> (24U - 8U * i) & 255U, 8);
    }
    return o;
}

static void add_chunk(bytes *b, const char *name, const uint8_t *data, size_t size) {
    if (b->room - b->size < size + 12U) {
        b->room = (b->room + size + 12U) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    if (size != 0U) {
        memmove(b->at + b->size + 8U, data, size);
    }
    b->size += pag_end_chunk(b->at + b->size, name, size);
}

static void add_colours(bytes *b, const plan *p) {
    uint8_t data[768];
    const uint32_t gray = any(2);
    for (uint32_t i = 0; i < sizeof data; ++i) {
        data[i] = (gray != 0U && i % 3U != 0U) ? data[i - 1U] : (uint8_t)any(256);
    }
    const uint32_t count = 1U + any((p->kind == 3U && any(4) != 0U) ? 1U << p->bits : 256U);
    if (p->kind == 3U) {
        add_chunk(b, "PLTE", data, (size_t)count * 3U);
    } else if (any(4) == 0U) { /* nobody needs it, but libpng refuses an empty one */
        add_chunk(b, "PLTE", data, any(2) != 0U ? count * 3U : 1U + any(sizeof data));
        b->at[b->size - 1U] ^= (uint8_t)any(2);
    }
    if (any(2) == 0U && (p->kind & 4U) == 0U) {
        for (uint32_t i = 0; p->kind != 3U && i < 6U; i += 2U) { /* a key of a few bits is met now and then */
            data[i] = (uint8_t)(any(2) != 0U ? 0 : any(256));
            data[i + 1U] = (uint8_t)any(3);
        }
        add_chunk(b, "tRNS", data, (p->kind == 3U) ? 1U + any(count) : (p->kind == 0U) ? 2 : 6);
    }
}

/* Chunks of pixels: one for each part, or as many as luck wants, some of them empty. */
static void add_pixels(bytes *b, const plan *p, const odd *o) {
    const bool has_pieces = p->parts > 1U && any(2) == 0U;
    const bool has_bands = p->parts > 1U && (!has_pieces || any(9) == 0U);
    uint8_t data[4 + 12 * MOST_PARTS];
    pag_store_number(data, p->part_rows + ((p->lie == 4U) ? any(3) - 1U : 0U));
    if (has_pieces) {
        add_chunk(b, PAG_PIECES_NAME, data, 4);
    }
    const size_t bands = b->size;
    pag_store_number(data, p->parts);
    if (has_bands) {
        add_chunk(b, PAG_BANDS_NAME, data, 4U + (size_t)p->parts * 12U);
    }
    const uint32_t each = 1U + any(any(2) != 0U ? 70 : 100000);
    for (uint32_t i = 0; i <= p->parts; ++i) {
        const size_t end = (i == p->parts) ? o->out_size : p->begin[i + 1U];
        size_t at = p->begin[i];
        if (has_bands && i < p->parts) {
            pag_store_number(data + 4U + i * 12U, i * p->part_rows);
            pag_store_number(data + 8U + i * 12U, (i + 1U == p->parts) ? p->h - i * p->part_rows : p->part_rows);
            pag_store_number(data + 12U + i * 12U, (uint32_t)(b->size - bands));
        }
        while (at < end) {
            size_t some = (has_pieces && p->lie != 5U) ? end - at : any(20) == 0U ? 0U : 1U + any(each);
            some = (some < end - at) ? some : end - at;
            add_chunk(b, "IDAT", o->out + at, some);
            at += some;
        }
    }
    if (has_bands) {
        memcpy(b->at + bands + 8U, data + 0, 4U + (size_t)p->parts * 12U);
        (void)pag_end_chunk(b->at + bands, PAG_BANDS_NAME, 4U + (size_t)p->parts * 12U);
    }
}

static bytes make_file(void) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    plan p = make_plan();
    odd o = make_stream(&p);
    bytes b = {.at = malloc(8), .size = 8, .room = 8};
    CHECK(b.at != NULL);
    memcpy(b.at, signature, 8);
    uint8_t head[13] = {[8] = (uint8_t)p.bits, [9] = (uint8_t)p.kind, [12] = (uint8_t)(p.passes == 7U ? 1 : 0)};
    pag_store_number(head, p.w);
    pag_store_number(head + 4, p.h);
    add_chunk(&b, "IHDR", head, 13);
    add_colours(&b, &p);
    add_pixels(&b, &p, &o);
    add_chunk(&b, "IEND", NULL, 0);
    free(o.raw);
    free(o.most);
    free(o.out);
    return b;
}

static void give_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    if (b->size - b->read < size) {
        png_error(png, "end");
    }
    memcpy(data, b->at + b->read, size);
    b->read += size;
}

static uint32_t now[2]; /* the file, and how often it was broken */
static char last_warning[200];

static void take_warning(png_structp png, png_const_charp text) {
    (void)png;
    (void)snprintf(last_warning, sizeof last_warning, "%s", text);
}

static void take_error(png_structp png, png_const_charp text) {
    take_warning(png, text);
    png_longjmp(png, 1);
}

typedef enum ending {
    BROKEN, /* before the last pixel, or right behind it */
    WHOLE,
    LONGER, /* a whole stream with more bytes than the pixels need */
    LONGER_AND_BROKEN, /* or cut off, behind bytes that no pixel needs, where a reader may look or not */
} ending;

/* What zlib finds, since what libpng says about the end of a stream depends on the sizes of the chunks. */
static ending ending_of(const bytes *b) {
    const uint8_t *head = b->at + PAG_SIGNATURE + PAG_CHUNK_HEAD;
    const plan p = {.w = pag_number(head),
                    .h = pag_number(head + 4),
                    .bits = head[8],
                    .kind = head[9],
                    .passes = head[12] * 6U + 1U};
    uint8_t out[4096];
    z_stream z = {0};
    CHECK(inflateInit(&z) == Z_OK);
    int result = Z_OK;
    bool has_begun = false;
    for (size_t at = PAG_SIGNATURE; b->size - at >= 12U; at += (size_t)pag_number(b->at + at) + 12U) {
        const bool is_pixels = pag_is_named(b->at + at, "IDAT");
        if (has_begun && !is_pixels) {
            break;
        }
        has_begun = is_pixels;
        z.next_in = b->at + at + PAG_CHUNK_HEAD;
        z.avail_in = is_pixels ? pag_number(b->at + at) : 0U;
        do {
            z.next_out = out;
            z.avail_out = sizeof out;
            result = (result == Z_OK && is_pixels) ? inflate(&z, Z_NO_FLUSH) : result;
            result = (result == Z_BUF_ERROR) ? Z_OK : result;
        } while (result == Z_OK && z.avail_out == 0U);
    }
    const size_t size = mark_rows(&p, NULL);
    const bool has_ended = result == Z_STREAM_END;
    const bool is_longer = z.total_out > size;
    const bool is_whole = has_ended && z.total_out == size;
    (void)inflateEnd(&z);
    return is_whole ? WHOLE : !is_longer ? BROKEN : has_ended ? LONGER : LONGER_AND_BROKEN;
}

/* As 16 bits of red, green, blue and alpha, or null if libpng refuses the file. */
static uint8_t *read_theirs(bytes b) {
    volatile bool is_refused = false;
    last_warning[0] = 0;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, take_error, take_warning);
    png_infop info = png_create_info_struct(png);
    uint8_t *volatile p = NULL;
    uint8_t **volatile rows = NULL;
    CHECK(png != NULL && info != NULL);
    if (setjmp(png_jmpbuf(png)) == 0) {
        png_set_read_fn(png, &b, give_bytes);
        /* A head that says that copies reach less far than they do is forgiven here as well. */
        (void)png_set_option(png, PNG_MAXIMUM_INFLATE_WINDOW, PNG_OPTION_ON);
        png_read_info(png, info);
        png_set_expand_16(png);
        png_set_gray_to_rgb(png);
        png_set_add_alpha(png, 0xFFFF, PNG_FILLER_AFTER);
        const uint16_t one = 1;
        if (*(const uint8_t *)&one == 1U) {
            png_set_swap(png);
        }
        (void)png_set_interlace_handling(png);
        png_read_update_info(png, info);
        const size_t row = png_get_rowbytes(png, info);
        const uint32_t h = png_get_image_height(png, info);
        p = malloc(row * h);
        rows = malloc(h * sizeof *rows);
        CHECK(p != NULL && rows != NULL && row == (size_t)png_get_image_width(png, info) * 8U);
        for (uint32_t y = 0; y < h; ++y) {
            rows[y] = p + y * row;
        }
        png_read_image(png, rows);
        png_read_end(png, NULL);
    } else {
        is_refused = true;
    }
    png_destroy_read_struct(&png, &info, NULL);
    free(rows);
    if (is_refused) {
        free(p);
        return NULL;
    }
    return p;
}

/* Reads a file in all ways, and returns whether that worked. */
static bool compare(const bytes *b, bool is_sound) {
    pagella_info info;
    uint8_t *exact = malloc(b->size);
    CHECK(exact != NULL);
    memcpy(exact, b->at, b->size);
    const ending end = ending_of(b);
    uint8_t *theirs = read_theirs(*b);
    const bool is_right = theirs != NULL && end != BROKEN;
    const pagella_status head = pagella_read_info(exact, b->size, &info);
    if (head != PAGELLA_OK) {
        CHECK(theirs == NULL);
        free(exact);
        return false;
    }
    pagella_status status = PAGELLA_OK;
    for (uint32_t way = 0; way < 3U; ++way) {
        const pagella_layout layout = (pagella_layout)any(LAYOUTS);
        const bool fits = looks[layout].bits >= info.bits && (info.is_grey || !is_grey_layout(layout));
        const size_t row = (size_t)info.width * bytes_of(layout);
        const size_t stride = row + any(3);
        uint8_t *mine = malloc(stride * (info.height - 1U) + row);
        CHECK(mine != NULL);
        const pagella_options options = {.threads = (way == 0U) ? 1U : 3U + any(4)};
        const pagella_status got = pagella_read(exact, b->size, &options, layout, mine, stride);
        CHECK(fits || got == PAGELLA_UNSUPPORTED);
        if (fits) {
            status = (way == 0U || status == PAGELLA_UNSUPPORTED) ? got : status;
            CHECK(got == status || (way != 0U && status == PAGELLA_OK));
            /* Older versions of libpng want a list to be whole even where the pixels do not need it. */
            const bool is_hint = theirs == NULL && strcmp(last_warning, "PLTE: CRC error") == 0 && exact[25] != 3U;
            const bool is_open = end == LONGER_AND_BROKEN || is_hint;
            if ((!is_open && (got == PAGELLA_OK) != is_right) || (is_sound && got != PAGELLA_OK)) {
                (void)printf("file %u, %u: they %s (%s), here: %s\n", now[0], now[1],
                             theirs != NULL ? "read it" : "refuse it", last_warning, pagella_status_text(got));
                CHECK(false && "not the same verdict");
            }
        }
        for (size_t i = 0; got == PAGELLA_OK && theirs != NULL && i < (size_t)info.width * info.height; ++i) {
            uint16_t rgba[4];
            memcpy(rgba, theirs + i * 8U, 8);
            for (uint32_t k = 0; info.bits != 16U && k < 4U; ++k) {
                rgba[k] &= 255U;
            }
            const uint8_t *pixel = mine + i / info.width * stride + i % info.width * bytes_of(layout);
            CHECK(holds(layout, pixel, rgba, info.bits == 16U ? 16 : 8));
        }
        if (way == 2U) {
            check_rows(exact, b->size, &options, layout, got, mine, stride);
        }
        free(mine);
    }
    free(theirs);
    free(exact);
    return status == PAGELLA_OK;
}

/* Changes some bits of a chunk, or its name, and makes the checksum right again. */
static void break_file(bytes *b) {
    size_t places[64];
    uint32_t count = 0;
    for (size_t at = PAG_SIGNATURE; b->size - at >= 12U; at += (size_t)pag_number(b->at + at) + 12U) {
        places[(count < 64U) ? count : any(64)] = at;
        count += 1U;
    }
    const size_t at = places[any((count < 64U) ? count : 64U)];
    const uint32_t length = pag_number(b->at + at);
    if (length == 0U || pag_is_named(b->at + at, "IHDR")) {
        return;
    }
    const uint32_t near = (any(2) != 0U) ? length : (length < 30U) ? length : 30U;
    b->at[at + 8U + (any(2) != 0U ? any(near) : length - 1U - any(near))] ^= (uint8_t)(1U << any(8));
    char name[5] = {0};
    memcpy(name, b->at + at + 4U, 4);
    (void)pag_end_chunk(b->at + at, name, length);
}

static void keep(const bytes *b, const char *folder, uint32_t n, uint32_t i) {
    char path[4096];
    (void)snprintf(path, sizeof path, "%s/odd-%u-%u.png", folder, n, i);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL && fwrite(b->at, 1, b->size, f) == b->size && fclose(f) == 0);
}

int main(int argc, char **argv) {
    const uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    const uint32_t count = argc > 2 ? (uint32_t)atoi(argv[2]) : 1000;
    uint32_t sound = 0;
    for (uint32_t n = first; n < first + count; ++n) {
        state = n * UINT64_C(0x9E3779B97F4A7C15) + 3U;
        any(2);
        bytes b = make_file();
        for (uint32_t i = 0; i <= BREAKS; ++i) {
            now[0] = n, now[1] = i;
            if (argc > 3) {
                keep(&b, argv[3], n, i);
            }
            sound += compare(&b, i == 0U) ? 1U : 0U;
            break_file(&b);
        }
        free(b.at);
    }
    printf("%u odd files from %u, and %u broken ones: %u could be read\n", count, first, count * BREAKS, sound);
    return 0;
}
