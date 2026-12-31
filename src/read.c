#include "pagella.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "chunks.h"
#include "inflate.h"
#include "pool.h"
#include "read.h"
#include "rows_in.h"
#include "sums.h"
#include "threads.h"

enum {
    WORK = 192 * 1024, /* bytes that are read before they become pixels, while they are still at hand */
    PASSES = 7,
    GIVEN = 1024 * 1024, /* bytes of pixels that a sink gets at once, or one row */
};

#define USUAL_MEMORY (UINT64_C(256) << 20U)

/* A picture to be read. */
typedef struct job {
    const uint8_t *file;
    size_t size;
    pag_head head;
    pag_form form;
    uint8_t *pixels;
    size_t stride;
    size_t memory; /* that may still be taken */
    bool is_cut; /* the pixels' chunks end too early */
    /* Rows for a sink take turns in the pixels, behind the last one of those before. Null for a picture in memory. */
    const pagella_rows_sink *sink;
    uint32_t given; /* rows that the sink has */
    bool has_sink_failed;
} job;

/* Memory for rows on their way, one for each thread. */
typedef struct rows_room {
    uint8_t *unfilter; /* for rows that go straight into pixels */
    uint8_t *row, *above; /* for others: one that is being restored, and the one before */
    uint8_t *spread; /* pixels of an interlaced row */
} rows_room;

static size_t rows_room_size(const pag_head *h) {
    return pag_unfilter_room(h->width) + 2U * pag_row_bytes(h, h->width) + (size_t)h->width * 8U;
}

static rows_room rows_room_at(const pag_head *h, uint8_t *memory) {
    rows_room r = {.unfilter = memory};
    r.row = memory + pag_unfilter_room(h->width);
    r.above = r.row + pag_row_bytes(h, h->width);
    r.spread = r.above + pag_row_bytes(h, h->width);
    return r;
}

/* Which pixels rows are for: all, or those of a pass. */
typedef struct grid {
    uint32_t x, y; /* the first one */
    uint32_t across, down; /* from one to the next */
    uint32_t width, height; /* how many there are */
} grid;

static grid pass_of(const pag_head *h, uint32_t pass) {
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

/*
 * Turns filtered rows into pixels, from row y of a grid on, which goes to a place that a pass has no use for. The first
 * one of a piece has nothing above it.
 */
static bool place_rows(const job *j, rows_room *room, const grid *g, const uint8_t *rows, uint32_t count, uint32_t y,
                       uint8_t *place, bool is_first) {
    const pag_form *f = &j->form;
    if (f->move.from_bytes != 0U && !j->head.is_interlaced && pag_can_unfilter_rows()) {
        return pag_unfilter_rows(&f->move, rows, count, is_first ? NULL : place - j->stride, place, j->stride,
                                 room->unfilter);
    }
    const size_t size = pag_row_bytes(&j->head, g->width);
    const size_t step = (j->head.bits * pag_samples(j->head.kind) + 7U) / 8U;
    if (is_first) {
        memset(room->above, 0, size);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *from = rows + i * (size + 1U);
        if (from[0] >= PAG_FILTERS) {
            return false;
        }
        memcpy(room->row, from + 1, size);
        pag_unfilter((pag_filter)from[0], room->row, room->above, size, step);
        if (j->head.is_interlaced) {
            uint8_t *to = j->pixels + (size_t)(g->y + (y + i) * g->down) * j->stride;
            pag_row_place(f, room->row, g->width, room->spread);
            for (uint32_t x = 0; x < g->width; ++x) {
                memcpy(to + (size_t)(g->x + x * g->across) * f->to_bytes, room->spread + (size_t)x * f->to_bytes,
                       f->to_bytes);
            }
        } else {
            pag_row_place(f, room->row, g->width, place + i * j->stride);
        }
        uint8_t *swap = room->above;
        room->above = room->row;
        room->row = swap;
    }
    return true;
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
    if (j->size - at < PAG_CHUNK_HEAD || memcmp(j->file + at + 4, "IDAT", 4) != 0) {
        *is_cut = j->size - at < PAG_CHUNK_HEAD;
        return false;
    }
    const uint32_t whole = pag_number(j->file + at);
    const size_t there = j->size - at - PAG_CHUNK_HEAD;
    *is_cut = there < (uint64_t)whole + PAG_CHUNK_END;
    *length = (whole < there) ? whole : (uint32_t)there;
    return true;
}

/* Puts the contents of all chunks with pixels in a row. *joined is what has to be freed, if anything. */
static pagella_status join_pixels(job *j, const uint8_t **data, size_t *size, uint8_t **joined) {
    size_t total = 0;
    uint32_t length = 0;
    uint32_t count = 0;
    bool is_cut = false;
    for (size_t at = j->head.pixels; !is_cut && pixels_at(j, at, &length, &is_cut); ++count) {
        if (!is_cut && !pag_is_sound(j->file + at, length)) {
            return PAGELLA_DAMAGED;
        }
        total += length;
        at += is_cut ? 0U : (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
    j->is_cut = is_cut;
    *size = total;
    *data = j->file + j->head.pixels + PAG_CHUNK_HEAD;
    if (count <= 1U) {
        return PAGELLA_OK;
    }
    *joined = take(j, total);
    if (*joined == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    *data = *joined;
    uint8_t *to = *joined;
    size_t at = j->head.pixels;
    for (uint32_t i = 0; i < count; ++i) {
        (void)pixels_at(j, at, &length, &is_cut);
        memcpy(to, j->file + at + PAG_CHUNK_HEAD, length);
        to += length;
        at += (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
    return PAGELLA_OK;
}

/* The bytes of a stream that are at hand: up to at, of which those before used have become pixels. */
typedef struct flow {
    pag_inflate z;
    uint8_t *bytes;
    size_t room; /* PAG_BEHIND more can be written */
    size_t at, used;
    uint32_t adler;
} flow;

/* Makes sure that there is a whole line. The stream may have left more bytes than are wanted, which is an error. */
static bool flow_line(flow *f, size_t line, uint64_t wanted) {
    if (f->at - f->used >= line) {
        return true;
    }
    const size_t window = (f->at > PAG_WINDOW) ? f->at - PAG_WINDOW : 0U;
    const size_t from = (f->used < window) ? f->used : window;
    if (from > 0U) {
        memmove(f->bytes, f->bytes + from, f->at - from);
        f->at -= from;
        f->used -= from;
    }
    const size_t before = f->at;
    const size_t limit = (wanted < f->room - f->used) ? f->used + (size_t)wanted : f->room;
    if (!pag_inflate_until(&f->z, f->bytes, &f->at, limit) || f->at - f->used < line) {
        return false;
    }
    f->adler = pag_adler(f->adler, f->bytes + before, f->at - before);
    return f->at - f->used <= wanted;
}

/* Gives the sink what it does not have yet of some rows. */
static bool give_rows(job *j, uint32_t y, uint32_t count, const uint8_t *pixels) {
    const uint32_t old = (j->given <= y) ? 0U : (j->given - y < count) ? j->given - y : count;
    if (old < count) {
        j->has_sink_failed =
            !j->sink->write(j->sink->context, y + old, count - old, pixels + old * j->stride, j->stride);
        j->given = j->has_sink_failed ? j->given : y + count; /* so that nobody goes on behind them */
    }
    return !j->has_sink_failed;
}

/* Rows of a stream that is not interlaced, for the sink. */
static bool pass_rows(job *j, rows_room *room, const grid *g, const uint8_t *rows, uint32_t count, uint32_t y) {
    const size_t line = pag_row_bytes(&j->head, g->width) + 1U;
    const uint32_t most = (j->stride < GIVEN) ? (uint32_t)(GIVEN / j->stride) : 1U;
    for (uint32_t done = 0; done < count;) {
        const uint32_t some = (count - done < most) ? count - done : most;
        uint8_t *place = j->pixels + j->stride;
        if (!place_rows(j, room, g, rows + done * line, some, y + done, place, y + done == 0U) ||
            !give_rows(j, y + done, some, place)) {
            return false;
        }
        memcpy(j->pixels, place + (some - 1U) * j->stride, j->stride);
        done += some;
    }
    return true;
}

static bool flow_rows(job *j, flow *f, rows_room *room) {
    uint64_t wanted = 0;
    const uint32_t passes = j->head.is_interlaced ? PASSES : 1U;
    for (uint32_t pass = 0; pass < passes; ++pass) {
        const grid g = pass_of(&j->head, pass);
        wanted += (g.width != 0U) ? (uint64_t)(pag_row_bytes(&j->head, g.width) + 1U) * g.height : 0U;
    }
    for (uint32_t pass = 0; pass < passes; ++pass) {
        const grid g = pass_of(&j->head, pass);
        const size_t line = pag_row_bytes(&j->head, g.width) + 1U;
        for (uint32_t y = 0; g.width != 0U && y < g.height;) {
            if (!flow_line(f, line, wanted)) {
                return false;
            }
            const size_t whole = (f->at - f->used) / line;
            const uint32_t count = (whole < g.height - y) ? (uint32_t)whole : g.height - y;
            const uint8_t *rows = f->bytes + f->used;
            uint8_t *place = j->pixels + ((j->sink == NULL) ? y * j->stride : 0U);
            const bool is_passed = j->sink != NULL && !j->head.is_interlaced;
            if (is_passed ? !pass_rows(j, room, &g, rows, count, y)
                          : !place_rows(j, room, &g, rows, count, y, place, y == 0U)) {
                return false;
            }
            f->used += count * line;
            wanted -= (uint64_t)count * line;
            y += count;
        }
    }
    uint32_t adler = 0;
    return pag_inflate_finish(&f->z, f->bytes, f->at) && pag_inflate_trailer(&f->z, &adler) &&
           pag_is_whole(f->adler, adler);
}

static pagella_status read_data(job *j, const uint8_t *data, size_t size) {
    pagella_status status = PAGELLA_OK;
    const size_t line = pag_row_bytes(&j->head, j->head.width) + 1U;
    const uint64_t room = PAG_WINDOW + ((line > WORK / 4U) ? (uint64_t)line * 4U : WORK);
    flow *f = (flow *)(void *)take(j, sizeof *f);
    uint8_t *bytes = (f != NULL) ? take(j, room + PAG_BEHIND) : NULL;
    uint8_t *rows = (bytes != NULL) ? take(j, rows_room_size(&j->head)) : NULL;
    if (rows != NULL) {
        memset(&f->z, 0, sizeof f->z);
        f->bytes = bytes;
        f->room = (size_t)room;
        f->at = 0;
        f->used = 0;
        f->adler = 1;
        rows_room r = rows_room_at(&j->head, rows);
        const bool has_head = size >= PAG_ZLIB_HEAD;
        f->z.in = (pag_in){.next = data + (has_head ? PAG_ZLIB_HEAD : 0U), .end = data + size};
        const bool is_fine = has_head && pag_is_zlib_head(data) && flow_rows(j, f, &r);
        status = is_fine              ? PAGELLA_OK
                 : j->has_sink_failed ? PAGELLA_SINK_FAILED
                 : j->is_cut          ? PAGELLA_CUT_OFF
                                      : PAGELLA_DAMAGED;
    } else {
        status = PAGELLA_NO_MEMORY;
    }
    free(rows);
    free(bytes);
    free(f);
    return status;
}

static pagella_status read_in_order(job *j) {
    const uint8_t *data = NULL;
    uint8_t *joined = NULL;
    size_t size = 0;
    pagella_status status = join_pixels(j, &data, &size, &joined);
    status = (status == PAGELLA_OK) ? read_data(j, data, size) : status;
    free(joined);
    return status;
}

/* A file whose chunks can be read by themselves. */
typedef struct pieces {
    job *job;
    uint32_t count;
    size_t most_rows; /* of a piece */
    size_t line;
    size_t *at; /* of each chunk */
    uint32_t *adler; /* of each piece */
    uint32_t whole; /* of all, as the file says */
    uint8_t *memory; /* for each thread its share of it */
    size_t share;
    _Atomic bool has_failed;
    pthread_mutex_t lock; /* guards the sink, and what the job says of it */
    pthread_cond_t moved;
} pieces;

/* Waits until the sink has all rows in front. False when it will not have them. */
static bool give_in_turn(pieces *p, uint32_t y, uint32_t rows, const uint8_t *pixels) {
    job *j = p->job;
    pthread_mutex_lock(&p->lock);
    while (j->given != y && !atomic_load(&p->has_failed)) {
        pthread_cond_wait(&p->moved, &p->lock);
    }
    const bool is_fine = j->given == y && give_rows(j, y, rows, pixels);
    pthread_cond_broadcast(&p->moved);
    pthread_mutex_unlock(&p->lock);
    return is_fine;
}

static bool read_piece(pieces *p, uint8_t *memory, uint32_t index) {
    const job *j = p->job;
    const pag_head *h = &j->head;
    const uint8_t *chunk = j->file + p->at[index];
    const uint32_t length = pag_number(chunk);
    const bool is_last = index + 1U == p->count;
    const uint32_t y = index * h->piece_rows;
    const uint32_t rows = is_last ? h->height - y : h->piece_rows;
    const uint32_t head = (index == 0U) ? PAG_ZLIB_HEAD : 0U;
    if (length < head || !pag_is_sound(chunk, length) || (index == 0U && !pag_is_zlib_head(chunk + PAG_CHUNK_HEAD))) {
        return false;
    }
    pag_inflate *z = (pag_inflate *)(void *)memory;
    rows_room room = rows_room_at(h, memory + sizeof *z);
    uint8_t *bytes = memory + sizeof *z + rows_room_size(h);
    memset(z, 0, offsetof(pag_inflate, literals));
    z->in = (pag_in){.next = chunk + PAG_CHUNK_HEAD + head, .end = chunk + PAG_CHUNK_HEAD + length};
    const size_t wanted = rows * p->line;
    size_t at = 0;
    if (!pag_inflate_until(z, bytes, &at, wanted) || at != wanted || !pag_inflate_finish(z, bytes, at) ||
        z->in.next != z->in.end || (z->block == PAG_ENDED) != is_last || (index != 0U && bytes[0] > PAG_SUB)) {
        return false;
    }
    p->adler[index] = pag_adler(1, bytes, wanted);
    const grid g = pass_of(h, 0);
    if (j->sink == NULL) {
        return place_rows(j, &room, &g, bytes, rows, y, j->pixels + y * j->stride, true);
    }
    uint8_t *pixels = bytes + p->most_rows * p->line + PAG_BEHIND;
    return place_rows(j, &room, &g, bytes, rows, y, pixels, true) && give_in_turn(p, y, rows, pixels);
}

static void piece_task(void *context, uint32_t worker, uint32_t index) {
    pieces *p = context;
    if (!atomic_load_explicit(&p->has_failed, memory_order_relaxed) &&
        !read_piece(p, p->memory + worker * p->share, index)) {
        pthread_mutex_lock(&p->lock);
        atomic_store(&p->has_failed, true);
        pthread_cond_broadcast(&p->moved);
        pthread_mutex_unlock(&p->lock);
    }
}

/* False when the file does not keep what the chunk about pieces promises, or memory runs out. Nothing is lost then. */
static bool read_in_pieces(job *j, uint32_t asked) {
    const pag_head *h = &j->head;
    if (h->piece_rows == 0U || h->is_interlaced) {
        return false;
    }
    pieces p = {.job = j, .line = pag_row_bytes(h, h->width) + 1U};
    p.count = (h->height - 1U) / h->piece_rows + 1U;
    const uint64_t rows = (h->piece_rows < h->height) ? h->piece_rows : h->height;
    p.most_rows = (size_t)rows;
    const uint64_t pixels = (j->sink != NULL) ? rows * j->stride : 0U;
    const uint64_t share = sizeof(pag_inflate) + rows_room_size(h) + rows * p.line + PAG_BEHIND + pixels;
    const uint32_t threads = pag_threads_for((uint64_t)h->height * p.line, asked, p.count);
    const uint64_t list = (uint64_t)p.count * (sizeof *p.at + sizeof *p.adler);
    p.share = (size_t)((share + 63U) & ~UINT64_C(63));
    /* Each piece has a chunk, so that a small file cannot ask for much. */
    if (p.count > j->size / PAG_CHUNK_HEAD || share > j->memory / threads || list > j->memory - threads * share) {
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
            at += (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
        }
        uint32_t length = 0;
        bool is_cut = false;
        is_fine =
            is_fine && pixels_at(j, at, &length, &is_cut) && !is_cut && length == 4U && pag_is_sound(j->file + at, 4);
        p.whole = is_fine ? pag_number(j->file + at + PAG_CHUNK_HEAD) : 0U;
    }
    pag_pool *pool = is_fine ? pag_pool_open(threads) : NULL;
    if (pool != NULL) {
        pthread_mutex_init(&p.lock, NULL);
        pthread_cond_init(&p.moved, NULL);
        pag_pool_run(pool, p.count, piece_task, &p);
        pag_pool_close(pool);
        pthread_cond_destroy(&p.moved);
        pthread_mutex_destroy(&p.lock);
        is_fine = !atomic_load(&p.has_failed);
        uint32_t adler = 1;
        for (uint32_t i = 0; is_fine && i < p.count; ++i) {
            const uint64_t first = (uint64_t)i * h->piece_rows;
            const uint64_t count = (h->height - first < h->piece_rows) ? h->height - first : h->piece_rows;
            adler = pag_adler_join(adler, p.adler[i], count * p.line);
        }
        is_fine = is_fine && pag_is_whole(adler, p.whole);
    }
    free(p.memory);
    free(p.at);
    return is_fine && pool != NULL;
}

pagella_status pagella_read_info(const uint8_t *file, size_t size, pagella_info *info) {
    if (file == NULL || info == NULL) {
        return PAGELLA_BAD_ARGUMENT;
    }
    pag_head h;
    const pagella_status status = pag_read_head(file, size, &h);
    if (status == PAGELLA_OK) {
        *info = (pagella_info){
            .width = h.width,
            .height = h.height,
            .bits = h.bits,
            .has_alpha = h.kind == PAG_GREY_ALPHA || h.kind == PAG_RGBA || h.has_key,
            .is_grey = pag_is_grey(&h),
            .has_colours = h.has_colours,
            .is_animation = h.frames != 0U,
            .frames = (h.frames != 0U) ? h.frames : 1U,
            .loops = h.loops,
        };
    }
    return status;
}

/* Finds out about a file, and the least stride. */
static pagella_status begin(job *j, const uint8_t *file, size_t size, pagella_layout layout, uint64_t *stride) {
    if (file == NULL || (unsigned)layout >= PAG_LAYOUTS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    *j = (job){.file = file, .size = size};
    const pagella_status status = pag_read_head(file, size, &j->head);
    if (status != PAGELLA_OK) {
        return status;
    }
    if (!pag_form_make(&j->form, &j->head, layout)) {
        return PAGELLA_UNSUPPORTED;
    }
    *stride = (uint64_t)j->head.width * j->form.to_bytes;
    return (*stride > SIZE_MAX / 4U) ? PAGELLA_TOO_LARGE : PAGELLA_OK;
}

uint64_t pag_memory_limit(const pag_head *h, const pagella_options *options) {
    if (options != NULL && options->memory != 0U) {
        return options->memory;
    }
    const uint64_t usual = USUAL_MEMORY + (uint64_t)h->width * 16U * h->height;
    return (usual < SIZE_MAX) ? usual : SIZE_MAX;
}

pagella_status pag_read_stream(const pag_head *head, const uint8_t *data, size_t size, const pagella_options *options,
                               pagella_layout layout, uint8_t *pixels, size_t stride) {
    job j = {.head = *head, .pixels = pixels, .stride = stride};
    j.memory = (size_t)pag_memory_limit(head, options);
    if (!pag_form_make(&j.form, &j.head, layout)) {
        return PAGELLA_UNSUPPORTED;
    }
    const pagella_status status = read_data(&j, data, size);
    return (status == PAGELLA_NO_MEMORY && options->memory != 0U) ? PAGELLA_TOO_LARGE : status;
}

static pagella_status read_pixels(job *j, const pagella_options *options, uint8_t *pixels, size_t stride) {
    const size_t limit = (options != NULL) ? options->memory : 0U;
    j->memory = (size_t)pag_memory_limit(&j->head, options);
    j->pixels = pixels;
    j->stride = stride;
    /* The form points into its own job. */
    j->form.head = &j->head;
    if (read_in_pieces(j, (options != NULL) ? options->threads : 0U)) {
        return PAGELLA_OK;
    }
    if (j->has_sink_failed) {
        return PAGELLA_SINK_FAILED;
    }
    if (j->sink != NULL) { /* an interlaced picture is only known at its end */
        const uint64_t rows = j->head.is_interlaced ? j->head.height : GIVEN / stride + 2U;
        j->pixels = (rows <= j->memory / stride) ? take(j, rows * stride) : NULL;
        if (j->pixels == NULL) {
            return (limit != 0U) ? PAGELLA_TOO_LARGE : PAGELLA_NO_MEMORY;
        }
    }
    pagella_status status = read_in_order(j);
    if (j->sink != NULL) {
        if (status == PAGELLA_OK && j->head.is_interlaced && !give_rows(j, 0, j->head.height, j->pixels)) {
            status = PAGELLA_SINK_FAILED;
        }
        free(j->pixels);
    }
    return (status == PAGELLA_NO_MEMORY && limit != 0U) ? PAGELLA_TOO_LARGE : status;
}

pagella_status pagella_read(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                            uint8_t *pixels, size_t stride) {
    job j;
    uint64_t least = 0;
    const pagella_status status = (pixels != NULL) ? begin(&j, file, size, layout, &least) : PAGELLA_BAD_ARGUMENT;
    if (status != PAGELLA_OK) {
        return status;
    }
    return (stride < least) ? PAGELLA_BAD_ARGUMENT : read_pixels(&j, options, pixels, stride);
}

pagella_status pagella_read_new(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                                uint8_t **pixels, pagella_info *info) {
    job j;
    uint64_t stride = 0;
    pagella_status status = (pixels != NULL) ? begin(&j, file, size, layout, &stride) : PAGELLA_BAD_ARGUMENT;
    if (status != PAGELLA_OK) {
        return status;
    }
    if (j.head.height > SIZE_MAX / stride) {
        return PAGELLA_TOO_LARGE;
    }
    uint8_t *made = malloc((size_t)stride * j.head.height);
    if (made == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    status = read_pixels(&j, options, made, (size_t)stride);
    if (status != PAGELLA_OK) {
        free(made);
        return status;
    }
    *pixels = made;
    if (info != NULL) {
        (void)pagella_read_info(file, size, info);
    }
    return PAGELLA_OK;
}

pagella_status pagella_read_rows(const uint8_t *file, size_t size, const pagella_options *options,
                                 pagella_layout layout, const pagella_rows_sink *sink) {
    job j;
    uint64_t stride = 0;
    if (sink == NULL || sink->write == NULL) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pagella_status status = begin(&j, file, size, layout, &stride);
    if (status != PAGELLA_OK) {
        return status;
    }
    j.sink = sink;
    return read_pixels(&j, options, NULL, (size_t)stride);
}

void pagella_free(void *memory) {
    free(memory);
}

const char *pagella_status_text(pagella_status status) {
    switch (status) {
    case PAGELLA_OK:
        return "it worked";
    case PAGELLA_NO_MEMORY:
        return "there is not enough memory";
    case PAGELLA_BAD_ARGUMENT:
        return "an argument makes no sense";
    case PAGELLA_TOO_LARGE:
        return "it is larger than the format or a limit allows";
    case PAGELLA_SOURCE_FAILED:
        return "the function that gives the rows failed";
    case PAGELLA_SINK_FAILED:
        return "the function that takes the bytes or rows failed";
    case PAGELLA_NOT_PNG:
        return "this is not a PNG file";
    case PAGELLA_CUT_OFF:
        return "the file ends too early";
    case PAGELLA_DAMAGED:
        return "the file is damaged";
    case PAGELLA_UNSUPPORTED:
        return "the layout cannot hold the file, or the file needs what this library does not know";
    }
    return "unknown";
}
