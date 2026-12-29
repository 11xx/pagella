#include "pngtrial.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "chunks.h"
#include "inflate.h"
#include "pool.h"
#include "rows_in.h"
#include "sums.h"

enum {
    WORK = 192 * 1024, /* bytes that are read before they become pixels, while they are still at hand */
    ZLIB_HEAD = 2,
    THREAD_BYTES = 1 << 20, /* so many for each thread make it worth its start */
    USUAL_THREADS = 8,
    PASSES = 7,
};

#define USUAL_MEMORY (UINT64_C(256) << 20U)

/* A picture to be read. */
typedef struct job {
    const uint8_t *file;
    size_t size;
    pt_head head;
    pt_form form;
    uint8_t *pixels;
    size_t stride;
    size_t memory; /* that may still be taken */
    bool is_cut; /* the pixels' chunks end too early */
} job;

/* Memory for rows on their way, one for each thread. */
typedef struct rows_room {
    uint8_t *unfilter; /* for rows that go straight into pixels */
    uint8_t *row, *above; /* for others: one that is being restored, and the one before */
    uint8_t *spread; /* pixels of an interlaced row */
} rows_room;

static size_t rows_room_size(const pt_head *h) {
    return pt_unfilter_room(h->width) + 2U * pt_row_bytes(h, h->width) + (size_t)h->width * 8U;
}

static rows_room rows_room_at(const pt_head *h, uint8_t *memory) {
    rows_room r = {.unfilter = memory};
    r.row = memory + pt_unfilter_room(h->width);
    r.above = r.row + pt_row_bytes(h, h->width);
    r.spread = r.above + pt_row_bytes(h, h->width);
    return r;
}

/* Which pixels rows are for: all, or those of a pass. */
typedef struct grid {
    uint32_t x, y; /* the first one */
    uint32_t across, down; /* from one to the next */
    uint32_t width, height; /* how many there are */
} grid;

static grid pass_of(const pt_head *h, uint32_t pass) {
    static const uint8_t first[PASSES][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                             {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    if (!h->is_interlaced) {
        return (grid){.across = 1, .down = 1, .width = h->width, .height = h->height};
    }
    grid g = {.x = first[pass][0], .y = first[pass][1], .across = first[pass][2], .down = first[pass][3]};
    g.width = (h->width + g.across - 1U - g.x) / g.across;
    g.height = (h->height + g.down - 1U - g.y) / g.down;
    return g;
}

/* Turns filtered rows into pixels, from row y of a grid on. The first one of a piece has nothing above it. */
static bool place_rows(const job *j, rows_room *room, const grid *g, const uint8_t *rows, uint32_t count, uint32_t y,
                       bool is_first) {
    const pt_form *f = &j->form;
    if (f->move.from_bytes != 0U && !j->head.is_interlaced && pt_can_unfilter_rows()) {
        uint8_t *to = j->pixels + y * j->stride;
        return pt_unfilter_rows(&f->move, rows, count, is_first ? NULL : to - j->stride, to, j->stride, room->unfilter);
    }
    const size_t size = pt_row_bytes(&j->head, g->width);
    const size_t step = (j->head.bits * pt_samples(j->head.kind) + 7U) / 8U;
    if (is_first) {
        memset(room->above, 0, size);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *from = rows + i * (size + 1U);
        if (from[0] >= PT_FILTERS) {
            return false;
        }
        memcpy(room->row, from + 1, size);
        pt_unfilter((pt_filter)from[0], room->row, room->above, size, step);
        uint8_t *to = j->pixels + (size_t)(g->y + (y + i) * g->down) * j->stride;
        if (j->head.is_interlaced) {
            pt_row_place(f, room->row, g->width, room->spread);
            for (uint32_t x = 0; x < g->width; ++x) {
                memcpy(to + (size_t)(g->x + x * g->across) * f->to_bytes, room->spread + (size_t)x * f->to_bytes,
                       f->to_bytes);
            }
        } else {
            pt_row_place(f, room->row, g->width, to);
        }
        uint8_t *swap = room->above;
        room->above = room->row;
        room->row = swap;
    }
    return true;
}

static bool is_zlib_head(const uint8_t *p) {
    return (p[0] & 15U) == 8U && p[0] >> 4U <= 7U && (p[1] & 0x20U) == 0U && ((uint32_t)p[0] << 8U | p[1]) % 31U == 0U;
}

static uint8_t *take(job *j, uint64_t size) {
    if (size > j->memory) {
        return NULL;
    }
    uint8_t *p = malloc((size_t)size);
    j->memory -= (p != NULL) ? (size_t)size : 0U;
    return p;
}

/* The chunk with pixels at a place, if there is one. length is what the file has of it. */
static bool pixels_at(const job *j, size_t at, uint32_t *length, bool *is_cut) {
    if (j->size - at < PT_CHUNK_HEAD || memcmp(j->file + at + 4, "IDAT", 4) != 0) {
        *is_cut = j->size - at < PT_CHUNK_HEAD;
        return false;
    }
    const uint32_t whole = pt_number(j->file + at);
    const size_t there = j->size - at - PT_CHUNK_HEAD;
    *is_cut = there < (uint64_t)whole + PT_CHUNK_END;
    *length = (whole < there) ? whole : (uint32_t)there;
    return true;
}

static bool is_sound(const uint8_t *chunk, uint32_t length) {
    return pt_number(chunk + PT_CHUNK_HEAD + length) == pt_crc(0, chunk + 4, (size_t)length + 4U);
}

/* Puts the contents of all chunks with pixels in a row. *joined is what has to be freed, if anything. */
static pngtrial_status join_pixels(job *j, const uint8_t **data, size_t *size, uint8_t **joined) {
    size_t total = 0;
    uint32_t length = 0;
    uint32_t count = 0;
    bool is_cut = false;
    for (size_t at = j->head.pixels; !is_cut && pixels_at(j, at, &length, &is_cut); ++count) {
        if (!is_cut && !is_sound(j->file + at, length)) {
            return PNGTRIAL_DAMAGED;
        }
        total += length;
        at += is_cut ? 0U : (size_t)length + PT_CHUNK_HEAD + PT_CHUNK_END;
    }
    j->is_cut = is_cut;
    *size = total;
    *data = j->file + j->head.pixels + PT_CHUNK_HEAD;
    if (count <= 1U) {
        return PNGTRIAL_OK;
    }
    *joined = take(j, total);
    if (*joined == NULL) {
        return PNGTRIAL_NO_MEMORY;
    }
    *data = *joined;
    uint8_t *to = *joined;
    size_t at = j->head.pixels;
    for (uint32_t i = 0; i < count; ++i) {
        (void)pixels_at(j, at, &length, &is_cut);
        memcpy(to, j->file + at + PT_CHUNK_HEAD, length);
        to += length;
        at += (size_t)length + PT_CHUNK_HEAD + PT_CHUNK_END;
    }
    return PNGTRIAL_OK;
}

/* The bytes of a stream that are at hand: up to at, of which those before used have become pixels. */
typedef struct flow {
    pt_inflate z;
    uint8_t *bytes;
    size_t room; /* PT_BEHIND more can be written */
    size_t at, used;
    uint32_t adler;
} flow;

/* Makes sure that there is a whole line. The stream may have left more bytes than are wanted, which is an error. */
static bool flow_line(flow *f, size_t line, uint64_t wanted) {
    if (f->at - f->used >= line) {
        return true;
    }
    const size_t window = (f->at > PT_WINDOW) ? f->at - PT_WINDOW : 0U;
    const size_t from = (f->used < window) ? f->used : window;
    if (from > 0U) {
        memmove(f->bytes, f->bytes + from, f->at - from);
        f->at -= from;
        f->used -= from;
    }
    const size_t before = f->at;
    const size_t limit = (wanted < f->room - f->used) ? f->used + (size_t)wanted : f->room;
    if (!pt_inflate_until(&f->z, f->bytes, &f->at, limit) || f->at - f->used < line) {
        return false;
    }
    f->adler = pt_adler(f->adler, f->bytes + before, f->at - before);
    return f->at - f->used <= wanted;
}

static bool flow_rows(job *j, flow *f, rows_room *room) {
    uint64_t wanted = 0;
    const uint32_t passes = j->head.is_interlaced ? PASSES : 1U;
    for (uint32_t pass = 0; pass < passes; ++pass) {
        const grid g = pass_of(&j->head, pass);
        wanted += (g.width != 0U) ? (uint64_t)(pt_row_bytes(&j->head, g.width) + 1U) * g.height : 0U;
    }
    for (uint32_t pass = 0; pass < passes; ++pass) {
        const grid g = pass_of(&j->head, pass);
        const size_t line = pt_row_bytes(&j->head, g.width) + 1U;
        for (uint32_t y = 0; g.width != 0U && y < g.height;) {
            if (!flow_line(f, line, wanted)) {
                return false;
            }
            const size_t whole = (f->at - f->used) / line;
            const uint32_t count = (whole < g.height - y) ? (uint32_t)whole : g.height - y;
            if (!place_rows(j, room, &g, f->bytes + f->used, count, y, y == 0U)) {
                return false;
            }
            f->used += count * line;
            wanted -= (uint64_t)count * line;
            y += count;
        }
    }
    uint32_t adler = 0;
    return pt_inflate_finish(&f->z, f->bytes, f->at) && pt_inflate_trailer(&f->z, &adler) && adler == f->adler;
}

static pngtrial_status read_in_order(job *j) {
    const uint8_t *data = NULL;
    uint8_t *joined = NULL;
    size_t size = 0;
    pngtrial_status status = join_pixels(j, &data, &size, &joined);
    const size_t line = pt_row_bytes(&j->head, j->head.width) + 1U;
    const uint64_t room = PT_WINDOW + ((line > WORK / 4U) ? (uint64_t)line * 4U : WORK);
    flow *f = (status == PNGTRIAL_OK) ? (flow *)(void *)take(j, sizeof *f) : NULL;
    uint8_t *bytes = (f != NULL) ? take(j, room + PT_BEHIND) : NULL;
    uint8_t *rows = (bytes != NULL) ? take(j, rows_room_size(&j->head)) : NULL;
    if (rows != NULL) {
        memset(&f->z, 0, sizeof f->z);
        f->bytes = bytes;
        f->room = (size_t)room;
        f->at = 0;
        f->used = 0;
        f->adler = 1;
        rows_room r = rows_room_at(&j->head, rows);
        const bool has_head = size >= ZLIB_HEAD;
        f->z.in = (pt_in){.next = data + (has_head ? ZLIB_HEAD : 0U), .end = data + size};
        const bool is_fine = has_head && is_zlib_head(data) && flow_rows(j, f, &r);
        status = is_fine ? PNGTRIAL_OK : j->is_cut ? PNGTRIAL_CUT_OFF : PNGTRIAL_DAMAGED;
    } else if (status == PNGTRIAL_OK) {
        status = PNGTRIAL_NO_MEMORY;
    }
    free(rows);
    free(bytes);
    free(f);
    free(joined);
    return status;
}

/* A file whose chunks can be read by themselves. */
typedef struct pieces {
    const job *job;
    uint32_t count;
    size_t line;
    size_t *at; /* of each chunk */
    uint32_t *adler;
    uint8_t *memory; /* for each thread its share of it */
    size_t share;
    _Atomic bool has_failed;
} pieces;

static bool read_piece(const pieces *p, uint8_t *memory, uint32_t index) {
    const job *j = p->job;
    const pt_head *h = &j->head;
    const uint8_t *chunk = j->file + p->at[index];
    const uint32_t length = pt_number(chunk);
    const bool is_last = index + 1U == p->count;
    const uint32_t y = index * h->piece_rows;
    const uint32_t rows = is_last ? h->height - y : h->piece_rows;
    const uint32_t head = (index == 0U) ? ZLIB_HEAD : 0U;
    if (length < head || !is_sound(chunk, length) || (index == 0U && !is_zlib_head(chunk + PT_CHUNK_HEAD))) {
        return false;
    }
    pt_inflate *z = (pt_inflate *)(void *)memory;
    rows_room room = rows_room_at(h, memory + sizeof *z);
    uint8_t *bytes = memory + sizeof *z + rows_room_size(h);
    memset(z, 0, offsetof(pt_inflate, literals));
    z->in = (pt_in){.next = chunk + PT_CHUNK_HEAD + head, .end = chunk + PT_CHUNK_HEAD + length};
    const size_t wanted = rows * p->line;
    size_t at = 0;
    if (!pt_inflate_until(z, bytes, &at, wanted) || at != wanted || !pt_inflate_finish(z, bytes, at) ||
        (z->block == PT_ENDED) != is_last || (index != 0U && bytes[0] > PT_SUB)) {
        return false;
    }
    p->adler[index] = pt_adler(1, bytes, wanted);
    if (is_last) { /* what the file says of the whole */
        uint32_t all = 1;
        if (!pt_inflate_trailer(z, &all)) {
            return false;
        }
        p->adler[p->count] = all;
    }
    const grid g = pass_of(h, 0);
    return place_rows(j, &room, &g, bytes, rows, y, true);
}

static void piece_task(void *context, uint32_t worker, uint32_t index) {
    pieces *p = context;
    if (!atomic_load_explicit(&p->has_failed, memory_order_relaxed) &&
        !read_piece(p, p->memory + worker * p->share, index)) {
        atomic_store_explicit(&p->has_failed, true, memory_order_relaxed);
    }
}

static uint32_t threads_for(uint64_t bytes, uint32_t asked, uint32_t count) {
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    uint64_t threads = (asked != 0U)                   ? asked
                       : (cores >= 2L * USUAL_THREADS) ? USUAL_THREADS
                                                       : (uint64_t)(cores + 1L) / 2U;
    const uint64_t worth = bytes / THREAD_BYTES + 1U;
    threads = (threads < worth) ? threads : worth;
    threads = (threads < count) ? threads : count;
    return (threads < PT_MOST_THREADS) ? (uint32_t)threads : PT_MOST_THREADS;
}

/* False when the file does not keep what the chunk about pieces promises, or memory runs out. Nothing is lost then. */
static bool read_in_pieces(job *j, uint32_t asked) {
    const pt_head *h = &j->head;
    if (h->piece_rows == 0U || h->is_interlaced) {
        return false;
    }
    pieces p = {.job = j, .line = pt_row_bytes(h, h->width) + 1U};
    p.count = (h->height - 1U) / h->piece_rows + 1U;
    const uint64_t rows = (h->piece_rows < h->height) ? h->piece_rows : h->height;
    const uint64_t share = sizeof(pt_inflate) + rows_room_size(h) + rows * p.line + PT_BEHIND;
    const uint32_t threads = threads_for((uint64_t)h->height * p.line, asked, p.count);
    const uint64_t list = (uint64_t)p.count * (sizeof *p.at + sizeof *p.adler) + sizeof *p.adler;
    p.share = (size_t)((share + 63U) & ~UINT64_C(63));
    /* Each piece has a chunk, so that a small file cannot ask for much. */
    if (p.count > j->size / PT_CHUNK_HEAD || share > j->memory / threads || list > j->memory - threads * share) {
        return false;
    }
    p.at = malloc((size_t)list);
    p.memory = malloc(threads * p.share);
    bool is_fine = p.at != NULL && p.memory != NULL;
    if (is_fine) {
        p.adler = (uint32_t *)(void *)(p.at + p.count);
        size_t at = h->pixels;
        for (uint32_t i = 0; is_fine && i < p.count; ++i) {
            uint32_t length = 0;
            bool is_cut = false;
            is_fine = pixels_at(j, at, &length, &is_cut) && !is_cut;
            p.at[i] = at;
            at += (size_t)length + PT_CHUNK_HEAD + PT_CHUNK_END;
        }
    }
    pt_pool *pool = is_fine ? pt_pool_open(threads) : NULL;
    if (pool != NULL) {
        pt_pool_run(pool, p.count, piece_task, &p);
        pt_pool_close(pool);
        is_fine = !atomic_load(&p.has_failed);
        uint32_t adler = 1;
        for (uint32_t i = 0; is_fine && i < p.count; ++i) {
            const uint64_t first = (uint64_t)i * h->piece_rows;
            const uint64_t count = (h->height - first < h->piece_rows) ? h->height - first : h->piece_rows;
            adler = pt_adler_join(adler, p.adler[i], count * p.line);
        }
        is_fine = is_fine && adler == p.adler[p.count];
    }
    free(p.memory);
    free(p.at);
    return is_fine && pool != NULL;
}

pngtrial_status pngtrial_read_info(const uint8_t *file, size_t size, pngtrial_info *info) {
    if (file == NULL || info == NULL) {
        return PNGTRIAL_BAD_ARGUMENT;
    }
    pt_head h;
    const pngtrial_status status = pt_read_head(file, size, &h);
    if (status == PNGTRIAL_OK) {
        *info = (pngtrial_info){
            .width = h.width,
            .height = h.height,
            .bits = h.bits,
            .has_alpha = h.kind == PT_GREY_ALPHA || h.kind == PT_RGBA || h.has_key,
            .has_colours = h.has_colours,
        };
    }
    return status;
}

/* Finds out about a file, and the least stride. */
static pngtrial_status begin(job *j, const uint8_t *file, size_t size, pngtrial_layout layout, uint64_t *stride) {
    if (file == NULL || (unsigned)layout > PNGTRIAL_RGBA16) {
        return PNGTRIAL_BAD_ARGUMENT;
    }
    *j = (job){.file = file, .size = size};
    const pngtrial_status status = pt_read_head(file, size, &j->head);
    if (status != PNGTRIAL_OK) {
        return status;
    }
    if (!pt_form_make(&j->form, &j->head, layout)) {
        return PNGTRIAL_UNSUPPORTED;
    }
    *stride = (uint64_t)j->head.width * j->form.to_bytes;
    return (*stride > SIZE_MAX / 4U) ? PNGTRIAL_TOO_LARGE : PNGTRIAL_OK;
}

static pngtrial_status read_pixels(job *j, const pngtrial_options *options, uint8_t *pixels, size_t stride) {
    const uint64_t usual = USUAL_MEMORY + (uint64_t)j->head.width * 16U * j->head.height;
    const size_t limit = (options != NULL) ? options->memory : 0U;
    j->memory = (limit != 0U) ? limit : (usual < SIZE_MAX) ? (size_t)usual : SIZE_MAX;
    j->pixels = pixels;
    j->stride = stride;
    /* The form points into its own job. */
    j->form.head = &j->head;
    if (read_in_pieces(j, (options != NULL) ? options->threads : 0U)) {
        return PNGTRIAL_OK;
    }
    const pngtrial_status status = read_in_order(j);
    return (status == PNGTRIAL_NO_MEMORY && limit != 0U) ? PNGTRIAL_TOO_LARGE : status;
}

pngtrial_status pngtrial_read(const uint8_t *file, size_t size, const pngtrial_options *options, pngtrial_layout layout,
                              uint8_t *pixels, size_t stride) {
    job j;
    uint64_t least = 0;
    const pngtrial_status status = (pixels != NULL) ? begin(&j, file, size, layout, &least) : PNGTRIAL_BAD_ARGUMENT;
    if (status != PNGTRIAL_OK) {
        return status;
    }
    return (stride < least) ? PNGTRIAL_BAD_ARGUMENT : read_pixels(&j, options, pixels, stride);
}

pngtrial_status pngtrial_read_new(const uint8_t *file, size_t size, const pngtrial_options *options,
                                  pngtrial_layout layout, uint8_t **pixels, pngtrial_info *info) {
    job j;
    uint64_t stride = 0;
    pngtrial_status status = (pixels != NULL) ? begin(&j, file, size, layout, &stride) : PNGTRIAL_BAD_ARGUMENT;
    if (status != PNGTRIAL_OK) {
        return status;
    }
    if (j.head.height > SIZE_MAX / stride) {
        return PNGTRIAL_TOO_LARGE;
    }
    uint8_t *made = malloc((size_t)stride * j.head.height);
    if (made == NULL) {
        return PNGTRIAL_NO_MEMORY;
    }
    status = read_pixels(&j, options, made, (size_t)stride);
    if (status != PNGTRIAL_OK) {
        free(made);
        return status;
    }
    *pixels = made;
    if (info != NULL) {
        (void)pngtrial_read_info(file, size, info);
    }
    return PNGTRIAL_OK;
}

void pngtrial_free(void *memory) {
    free(memory);
}

const char *pngtrial_status_text(pngtrial_status status) {
    switch (status) {
    case PNGTRIAL_OK:
        return "it worked";
    case PNGTRIAL_NO_MEMORY:
        return "there is not enough memory";
    case PNGTRIAL_BAD_ARGUMENT:
        return "an argument makes no sense";
    case PNGTRIAL_TOO_LARGE:
        return "it is larger than the format or a limit allows";
    case PNGTRIAL_NOT_PNG:
        return "this is not a PNG file";
    case PNGTRIAL_CUT_OFF:
        return "the file ends too early";
    case PNGTRIAL_DAMAGED:
        return "the file is damaged";
    case PNGTRIAL_UNSUPPORTED:
        return "the file needs what this library does not know, or a layout with 16 bits";
    }
    return "unknown";
}
