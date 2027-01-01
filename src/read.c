#include "pagella.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "chunks.h"
#include "feed.h"
#include "inflate.h"
#include "pool.h"
#include "read.h"
#include "rows_in.h"
#include "sums.h"
#include "threads.h"
#include "zones.h"

enum {
    WORK = 192 * 1024, /* bytes that are read before they become pixels, while they are still at hand */
    SUM_STEP = 16 * 1024, /* bytes after which their checksum follows */
    PASSES = 7,
    AT_ONCE = 8, /* rows of a pass that are restored before they are spread out */
    GIVEN = 1024 * 1024, /* bytes of pixels that a sink gets at once, or one row */
    WAITING = 8 * 1024 * 1024, /* and that a thread may hold until it is their turn */
    LISTED = 16 * 1024, /* most stretches that are listed for a sink, whose memory must not grow with the height */
};

#define USUAL_MEMORY (UINT64_C(256) << 20U)

/* A picture to be read. */
typedef struct job {
    const uint8_t *file; /* or a stream alone, without any chunks */
    size_t size;
    bool is_stream;
    pag_head head;
    pag_form form;
    uint8_t *pixels;
    size_t stride;
    size_t memory; /* that may still be taken */
    /* Rows for a sink take turns in the pixels, behind the last one of those before. Null for a picture in memory. */
    const pagella_rows_sink *sink;
    uint32_t given; /* rows that the sink has */
    uint32_t above, enough; /* rows in front of a part, which the sink ignores, and all with those of the part */
    bool has_sink_failed;
} job;

/* Memory for rows on their way, one for each thread. */
typedef struct rows_room {
    uint8_t *unfilter; /* for rows that go straight into pixels */
    uint8_t *row, *above; /* for others: one that is being restored, and the one before */
    uint8_t *pass; /* pixels of an interlaced picture: the row before, and those that are being spread out */
} rows_room;

static uint64_t rows_room_size(const pag_head *h) {
    return pag_unfilter_room(h->width) + (uint64_t)pag_row_bytes(h, h->width) * 2U +
           (h->is_interlaced ? (uint64_t)h->width * 4U * (AT_ONCE + 1U) : 0U);
}

static rows_room rows_room_at(const pag_head *h, uint8_t *memory) {
    rows_room r = {.unfilter = memory};
    r.row = memory + pag_unfilter_room(h->width);
    r.above = r.row + pag_row_bytes(h, h->width);
    r.pass = r.above + pag_row_bytes(h, h->width);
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

/* Puts a row of a pass where its pixels belong. */
static void spread_row(const job *j, const grid *g, uint32_t y, const uint8_t *from) {
    const uint32_t bytes = j->form.to_bytes;
    const size_t step = (size_t)g->across * bytes;
    uint8_t *to = j->pixels + (size_t)(g->y + y * g->down) * j->stride + (size_t)g->x * bytes;
    if (g->across == 1U) {
        memcpy(to, from, (size_t)g->width * bytes);
    } else if (bytes == 4U) {
        for (uint32_t x = 0; x < g->width; ++x) {
            memcpy(to + x * step, from + (size_t)x * 4U, 4);
        }
    } else if (bytes == 3U) {
        for (uint32_t x = 0; x < g->width; ++x) {
            memcpy(to + x * step, from + (size_t)x * 3U, 3);
        }
    } else {
        for (uint32_t x = 0; x < g->width; ++x) {
            memcpy(to + x * step, from + (size_t)x * bytes, bytes);
        }
    }
}

/* The same as place_rows for a pass of a picture whose rows can go straight into pixels. */
static bool place_pass(const job *j, rows_room *room, const grid *g, const uint8_t *rows, uint32_t count, uint32_t y,
                       bool is_first) {
    pag_move move = j->form.move;
    move.width = g->width;
    const size_t line = (size_t)g->width * move.from_bytes + 1U;
    const size_t size = (size_t)g->width * move.to_bytes;
    uint8_t *made = room->pass + size;
    for (uint32_t done = 0; done < count;) {
        const uint32_t some = (count - done < AT_ONCE) ? count - done : AT_ONCE;
        const uint8_t *above = (is_first && done == 0U) ? NULL : room->pass;
        if (!pag_unfilter_rows(&move, rows + done * line, some, above, made, size, room->unfilter)) {
            return false;
        }
        for (uint32_t i = 0; i < some; ++i) {
            spread_row(j, g, y + done + i, made + i * size);
        }
        memcpy(room->pass, made + (some - 1U) * size, size);
        done += some;
    }
    return true;
}

/*
 * Turns filtered rows into pixels, from row y of a grid on, which goes to a place that a pass has no use for. The first
 * one of a piece has nothing above it.
 */
static bool place_rows(const job *j, rows_room *room, const grid *g, const uint8_t *rows, uint32_t count, uint32_t y,
                       uint8_t *place, bool is_first) {
    const pag_form *f = &j->form;
    if (f->move.from_bytes != 0U && pag_can_unfilter_rows()) {
        if (j->head.is_interlaced) {
            return place_pass(j, room, g, rows, count, y, is_first);
        }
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
            pag_row_place(f, room->row, g->width, room->pass);
            spread_row(j, g, y + i, room->pass);
        } else {
            pag_row_place(f, room->row, g->width, place + i * j->stride);
        }
        uint8_t *swap = room->above;
        room->above = room->row;
        room->row = swap;
    }
    return true;
}

/* The bytes of a stream that are at hand: up to at, of which those before used have become pixels. */
typedef struct flow {
    pag_feed feed;
    uint8_t *bytes;
    size_t room; /* twice PAG_BEHIND more can be written: once by the rows, and once by what follows them */
    size_t at, used;
    uint32_t adler;
    pag_inflate z; /* last, since it ends with tables that need no beginning */
} flow;

/* Makes sure that there is a whole line. The stream may have left more bytes than are wanted. */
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
    const size_t limit = (wanted < f->room - f->used) ? f->used + (size_t)wanted : f->room;
    while (f->at < limit) {
        const size_t before = f->at;
        const size_t step = (limit - before < SUM_STEP) ? limit : before + SUM_STEP;
        if (!pag_inflate_until(&f->z, f->bytes, &f->at, step)) {
            return false;
        }
        f->adler = pag_adler(f->adler, f->bytes + before, f->at - before);
        if (f->at < step) { /* the stream has ended */
            break;
        }
    }
    return f->at - f->used >= line;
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

/* Rows that can be read by themselves, and the chunks that hold them. */
typedef struct stretch {
    size_t at, end; /* its first chunk, and that of the next stretch or SIZE_MAX */
    uint32_t first, rows; /* of the picture, or of each pass when it is interlaced */
    uint32_t adler; /* of its bytes, once they are read */
    uint32_t said; /* what the stream says behind the last one */
    bool has_more; /* the stream goes on behind the last row */
    uint8_t *pixels; /* where they go, or null for the sink, a few at a time */
    bool is_passed; /* it stands above a part, and has to be sound but goes nowhere */
} stretch;

/* Bytes of the rows of a stretch before they are compressed. */
static uint64_t stretch_bytes(const pag_head *h, const stretch *s) {
    uint64_t sum = 0;
    for (uint32_t pass = 0; pass < (h->is_interlaced ? PASSES : 1U); ++pass) {
        const grid g = pass_of(h, pass);
        const uint32_t rows = h->is_interlaced ? g.height : s->rows;
        sum += (g.width != 0U) ? (uint64_t)(pag_row_bytes(h, g.width) + 1U) * rows : 0U;
    }
    return sum;
}

static bool have_filters(const uint8_t *rows, uint32_t count, size_t line) {
    bool are_fine = true;
    for (uint32_t i = 0; i < count; ++i) {
        are_fine = are_fine && rows[i * line] < PAG_FILTERS;
    }
    return are_fine;
}

static bool flow_rows(job *j, flow *f, rows_room *room, const stretch *s, uint64_t wanted) {
    for (uint32_t pass = 0; pass < (j->head.is_interlaced ? PASSES : 1U); ++pass) {
        const grid g = pass_of(&j->head, pass);
        const size_t line = pag_row_bytes(&j->head, g.width) + 1U;
        const uint32_t end = j->head.is_interlaced ? g.height : s->first + s->rows;
        for (uint32_t y = s->first; g.width != 0U && y < end;) {
            if (!flow_line(f, line, wanted)) {
                return false;
            }
            const uint8_t *rows = f->bytes + f->used;
            const size_t whole = (f->at - f->used) / line;
            const uint32_t count = (whole < end - y) ? (uint32_t)whole : end - y;
            if (y == s->first && y != 0U && rows[0] > PAG_SUB) {
                return false;
            }
            const bool is_placed = s->is_passed ? have_filters(rows, count, line)
                                   : (s->pixels == NULL)
                                       ? pass_rows(j, room, &g, rows, count, y)
                                       : place_rows(j, room, &g, rows, count, y,
                                                    s->pixels + (size_t)(y - s->first) * j->stride, y == s->first);
            if (!is_placed) {
                return false;
            }
            f->used += count * line;
            wanted -= (uint64_t)count * line;
            y += count;
        }
    }
    return true;
}

/* Memory for reading a stretch: the state, rows of bytes, what is needed to restore them, and input. */
typedef struct needs {
    uint64_t rows, restoring, input, all;
} needs;

static needs needs_of(const job *j, const stretch *s) {
    const uint64_t line = pag_row_bytes(&j->head, j->head.width) + 1U;
    const uint64_t usual = PAG_WINDOW + ((line > WORK / 4U) ? line * 4U : WORK);
    const uint64_t wanted = stretch_bytes(&j->head, s);
    const uint64_t input = j->is_stream ? 0U : ((s->end < j->size) ? s->end : j->size) - s->at;
    needs n = {
        .rows = ((wanted < usual) ? wanted : usual) + 2U * PAG_BEHIND,
        .restoring = rows_room_size(&j->head),
        .input = (input < PAG_FEED_ROOM) ? input : PAG_FEED_ROOM,
    };
    n.all = sizeof(flow) + n.rows + n.restoring + n.input;
    return n;
}

/*
 * Reads a stretch, and all that follows it if it is the last one, but for bytes that no row needs. False when it is
 * damaged, or refers to anything before it. A stretch at row 0 begins with the head of the stream. What stands
 * behind a part of the picture is not looked at.
 */
static bool read_stretch(job *j, stretch *s, uint8_t *memory, bool is_last) {
    const needs n = needs_of(j, s);
    flow *f = (flow *)(void *)memory;
    memset(f, 0, offsetof(flow, z) + offsetof(pag_inflate, literals));
    f->bytes = memory + sizeof *f;
    f->room = (size_t)n.rows - 2U * PAG_BEHIND;
    f->adler = 1;
    rows_room room = rows_room_at(&j->head, f->bytes + n.rows);
    f->feed = (pag_feed){.file = j->file, .size = j->size, .next = s->at, .end = s->end, .room = (size_t)n.input};
    f->feed.buffer = f->bytes + n.rows + n.restoring;
    if (j->is_stream) {
        f->z.in = (pag_in){.next = j->file, .end = j->file + j->size};
    } else {
        f->z.feed = &f->feed;
        f->z.in = (pag_in){.next = f->feed.buffer, .end = f->feed.buffer};
    }
    const bool is_read =
        (s->first != 0U || pag_inflate_head(&f->z)) && flow_rows(j, f, &room, s, stretch_bytes(&j->head, s));
    s->adler = f->adler;
    if (j->enough < j->head.height && !j->head.is_interlaced && s->end == SIZE_MAX) {
        s->said = s->adler;
        return is_read && pag_feed_prove(&f->feed, (size_t)(f->z.in.end - f->z.in.next));
    }
    const bool is_whole = is_read && f->at == f->used && pag_inflate_finish(&f->z, f->bytes, &f->at) &&
                          (f->z.block == PAG_ENDED) == is_last && (!is_last || pag_inflate_trailer(&f->z, &s->said));
    s->has_more = is_read && f->at > f->used;
    return (j->is_stream || pag_feed_drain(&f->feed)) && (is_whole || s->has_more);
}

static pagella_status read_in_order(job *j) {
    stretch all = {.at = j->head.pixels, .end = SIZE_MAX, .rows = j->enough, .pixels = j->pixels};
    if (j->sink != NULL && !j->head.is_interlaced) {
        all.pixels = NULL;
    }
    const needs n = needs_of(j, &all);
    if (n.all > j->memory) {
        return PAGELLA_TOO_LARGE;
    }
    uint8_t *memory = malloc((size_t)n.all);
    if (memory == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    const pag_feed *feed = &((const flow *)(const void *)memory)->feed;
    const bool is_fine =
        read_stretch(j, &all, memory, true) && (all.has_more ? !feed->is_cut : pag_is_whole(all.adler, all.said));
    const bool is_cut = feed->is_cut && !feed->is_damaged;
    free(memory);
    return is_fine ? PAGELLA_OK : j->has_sink_failed ? PAGELLA_SINK_FAILED : is_cut ? PAGELLA_CUT_OFF : PAGELLA_DAMAGED;
}

/* How many stretches the file says it has. */
static uint32_t count_stretches(const job *j) {
    const pag_head *h = &j->head;
    if (h->is_interlaced) {
        return 1;
    }
    if (h->piece_rows != 0U) {
        return (h->height - 1U) / h->piece_rows + 1U;
    }
    /* For a sink, a band would have to wait in memory, which can be half of the picture. */
    return (h->bands != 0U && j->sink == NULL) ? pag_number(j->file + h->bands + PAG_CHUNK_HEAD) : 1U;
}

/* What the file says of stretch i, as far as it makes sense: they have to follow each other and fill the picture. */
static bool find_stretch(const job *j, stretch *s, uint32_t i, uint32_t count, uint32_t first) {
    const pag_head *h = &j->head;
    s->first = first;
    s->rows = h->piece_rows;
    if (h->piece_rows == 0U) {
        const uint8_t *band = j->file + h->bands + PAG_CHUNK_HEAD + 4U + (size_t)i * 12U;
        s->rows = pag_number(band + 4);
        s->at = h->bands + pag_number(band + 8); /* to be found among the chunks */
        if (pag_number(band) != first) {
            return false;
        }
    }
    const uint32_t left = h->height - first;
    s->rows = (h->piece_rows != 0U && i + 1U == count) ? left : s->rows;
    return s->rows != 0U && s->rows <= left && (s->rows == left) == (i + 1U == count);
}

/* Finds the chunks where stretches begin by going through all of them, since what a file says may be wrong. */
static bool find_chunks(const job *j, stretch *s, uint32_t count) {
    uint32_t length = 0;
    bool is_cut = false;
    uint32_t i = 0;
    for (size_t at = j->head.pixels; i < count && pag_pixels_at(j->file, j->size, at, &length, &is_cut) && !is_cut;) {
        if (j->head.piece_rows != 0U || s[i].at == at) {
            s[i].at = at;
            s[i].end = SIZE_MAX;
            if (i != 0U) {
                s[i - 1U].end = at;
            }
            i += 1U;
        }
        at += (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
    return i == count && s[0].at == j->head.pixels;
}

typedef struct stretches {
    job *job;
    stretch *all;
    uint32_t count, needed; /* those down to the end of a part, or all */
    uint8_t *memory; /* for each thread its share of it */
    size_t share;
    _Atomic bool has_failed;
    pthread_mutex_t lock; /* guards the sink, and what the job says of it */
    pthread_cond_t moved;
} stretches;

/* Waits until the sink has all rows in front. False when it will not have them. */
static bool give_in_turn(stretches *t, const stretch *s) {
    job *j = t->job;
    pthread_mutex_lock(&t->lock);
    while (j->given != s->first && !atomic_load(&t->has_failed)) {
        pthread_cond_wait(&t->moved, &t->lock);
    }
    const bool is_fine = j->given == s->first && give_rows(j, s->first, s->rows, s->pixels);
    pthread_cond_broadcast(&t->moved);
    pthread_mutex_unlock(&t->lock);
    return is_fine;
}

static void stretch_task(void *context, uint32_t worker, uint32_t index) {
    stretches *t = context;
    job *j = t->job;
    stretch *s = &t->all[index];
    uint8_t *memory = t->memory + worker * t->share;
    if (atomic_load_explicit(&t->has_failed, memory_order_relaxed)) {
        return;
    }
    s->pixels = (j->sink == NULL) ? j->pixels + (size_t)s->first * j->stride : memory + needs_of(j, s).all;
    if (!read_stretch(j, s, memory, index + 1U == t->count) || s->has_more ||
        (j->sink != NULL && !s->is_passed && !give_in_turn(t, s))) {
        pthread_mutex_lock(&t->lock);
        atomic_store(&t->has_failed, true);
        pthread_cond_broadcast(&t->moved);
        pthread_mutex_unlock(&t->lock);
    }
}

/* Reads the stretches that are needed, whose rows and chunks are known. */
static bool read_stretches(stretches *t, uint32_t asked) {
    job *j = t->job;
    const pag_head *h = &j->head;
    const uint64_t line = pag_row_bytes(h, h->width) + 1U;
    uint64_t share = 0;
    for (uint32_t i = 0; i < t->needed; ++i) {
        const needs n = needs_of(j, &t->all[i]);
        const uint64_t waiting = (j->sink != NULL) ? (uint64_t)t->all[i].rows * j->stride : 0U;
        if (waiting > WAITING) {
            return false;
        }
        share = (n.all + waiting > share) ? n.all + waiting : share;
    }
    share = (share + 63U) & ~UINT64_C(63);
    const uint32_t threads = pag_threads_for(line * j->enough, asked, t->needed);
    const uint64_t rest = (uint64_t)t->count * sizeof *t->all + pag_pool_size();
    if (threads < 2U || rest > j->memory || share > (j->memory - rest) / threads) {
        return false;
    }
    t->share = (size_t)share;
    t->memory = malloc(threads * t->share);
    pag_pool *pool = (t->memory != NULL) ? pag_pool_open(threads) : NULL;
    if (pool != NULL) {
        pthread_mutex_init(&t->lock, NULL);
        pthread_cond_init(&t->moved, NULL);
        pag_pool_run(pool, t->needed, stretch_task, t);
        pag_pool_close(pool);
        pthread_cond_destroy(&t->moved);
        pthread_mutex_destroy(&t->lock);
    }
    free(t->memory);
    if (pool == NULL || atomic_load(&t->has_failed) || t->needed < t->count) {
        return pool != NULL && !atomic_load(&t->has_failed);
    }
    uint32_t adler = 1;
    for (uint32_t i = 0; i < t->count; ++i) {
        adler = pag_adler_join(adler, t->all[i].adler, t->all[i].rows * line);
    }
    return pag_is_whole(adler, t->all[t->count - 1U].said);
}

/*
 * Reads what the file promises can be read by itself on several threads. False when the promise is broken, memory runs
 * out or there is nothing to gain. Reading in order then says what there is to say.
 */
static bool read_at_once(job *j, uint32_t asked) {
    stretches t = {.job = j, .count = count_stretches(j)};
    /* Each one has a chunk, so that a small file cannot ask for much. */
    if (t.count < 2U || t.count > j->size / PAG_CHUNK_HEAD || asked == 1U || t.count > j->memory / sizeof *t.all ||
        (j->sink != NULL && t.count > LISTED)) {
        return false;
    }
    t.needed = (j->enough < j->head.height) ? (j->enough - 1U) / j->head.piece_rows + 1U : t.count;
    const uint32_t known = t.needed + (t.needed < t.count ? 1U : 0U); /* the next one says where the last one ends */
    t.all = calloc(known, sizeof *t.all);
    bool is_fine = t.all != NULL;
    uint32_t first = 0;
    for (uint32_t i = 0; is_fine && i < known; ++i) {
        is_fine = find_stretch(j, &t.all[i], i, t.count, first);
        first += t.all[i].rows;
        t.all[i].is_passed = first <= j->above;
        j->given = t.all[i].is_passed ? first : j->given;
    }
    is_fine = is_fine && find_chunks(j, t.all, known) && read_stretches(&t, asked);
    free(t.all);
    return is_fine;
}

/* For pag_read_zones. room is the memory of a thread for rows on their way. */
static bool place_zone_rows(const void *context, void *room, const uint8_t *rows, uint32_t count, uint32_t y,
                            const uint8_t *above, uint8_t *last) {
    const job *j = context;
    const size_t size = pag_row_bytes(&j->head, j->head.width);
    rows_room r = rows_room_at(&j->head, room);
    if (above != NULL) {
        memcpy(r.above, above, size);
    }
    const grid g = pass_of(&j->head, 0);
    const bool is_fine = place_rows(j, &r, &g, rows, count, y, j->pixels + (size_t)y * j->stride, above == NULL);
    memcpy(last, r.above, size);
    return is_fine;
}

static bool read_in_zones(const job *j, uint32_t asked) {
    const pag_zones_task task = {
        .file = j->file,
        .size = j->size,
        .head = &j->head,
        .memory = j->memory,
        .room = rows_room_size(&j->head),
        .context = j,
        .place = place_zone_rows,
    };
    return asked != 1U && j->sink == NULL && pag_read_zones(&task, asked);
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
    j->enough = j->head.height;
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
    const uint64_t pixels = (uint64_t)h->width * h->height;
    return (pixels < (SIZE_MAX - USUAL_MEMORY) / 16U) ? USUAL_MEMORY + pixels * 16U : SIZE_MAX;
}

static void set_limit(job *j, const pagella_options *options) {
    j->memory = (size_t)pag_memory_limit(&j->head, options);
}

pagella_status pag_read_stream(const pag_head *head, const uint8_t *data, size_t size, const pagella_options *options,
                               pagella_layout layout, uint8_t *pixels, size_t stride) {
    job j = {.file = data, .size = size, .is_stream = true, .head = *head, .pixels = pixels, .stride = stride};
    set_limit(&j, options);
    j.enough = head->height;
    if (!pag_form_make(&j.form, &j.head, layout)) {
        return PAGELLA_UNSUPPORTED;
    }
    return read_in_order(&j);
}

static pagella_status read_pixels(job *j, const pagella_options *options, uint8_t *pixels, size_t stride) {
    set_limit(j, options);
    j->pixels = pixels;
    j->stride = stride;
    /* The form points into its own job. */
    j->form.head = &j->head;
    const uint32_t threads = (options != NULL) ? options->threads : 0U;
    if (read_at_once(j, threads) || read_in_zones(j, threads)) {
        return PAGELLA_OK;
    }
    if (j->has_sink_failed) {
        return PAGELLA_SINK_FAILED;
    }
    if (j->sink != NULL) { /* an interlaced picture is only known at its end */
        const uint64_t rows = j->head.is_interlaced ? j->head.height : GIVEN / stride + 2U;
        if (rows > j->memory / stride) {
            return PAGELLA_TOO_LARGE;
        }
        j->pixels = malloc((size_t)rows * stride);
        if (j->pixels == NULL) {
            return PAGELLA_NO_MEMORY;
        }
        j->memory -= (size_t)rows * stride;
        j->given = (j->above != 0U) ? 0U : j->given; /* what was passed may have been the wrong rows */
    }
    pagella_status status = read_in_order(j);
    if (status != PAGELLA_OK && j->enough < j->head.height) { /* the rest may still show that the part is right */
        j->enough = j->head.height;
        j->given = 0;
        status = read_in_order(j);
    }
    if (j->sink != NULL) {
        if (status == PAGELLA_OK && j->head.is_interlaced && !give_rows(j, 0, j->head.height, j->pixels)) {
            status = PAGELLA_SINK_FAILED;
        }
        free(j->pixels);
    }
    return status;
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

/* Where the rows of a part go. */
typedef struct part {
    pagella_rectangle place;
    uint8_t *pixels;
    size_t stride;
    uint32_t bytes; /* of a pixel */
} part;

static bool take_part(void *context, uint32_t first_row, uint32_t rows, const uint8_t *pixels, size_t stride) {
    const part *p = context;
    const pagella_rectangle *r = &p->place;
    for (uint32_t y = (first_row < r->top) ? r->top : first_row; y < first_row + rows && y - r->top < r->height; ++y) {
        const uint8_t *from = pixels + (y - first_row) * stride + (size_t)r->left * p->bytes;
        memcpy(p->pixels + (y - r->top) * p->stride, from, (size_t)r->width * p->bytes);
    }
    return true;
}

pagella_status pagella_read_part(const uint8_t *file, size_t size, const pagella_options *options,
                                 pagella_layout layout, pagella_rectangle place, uint8_t *pixels, size_t stride) {
    job j;
    uint64_t row = 0;
    const pagella_status status = (pixels != NULL) ? begin(&j, file, size, layout, &row) : PAGELLA_BAD_ARGUMENT;
    if (status != PAGELLA_OK) {
        return status;
    }
    const uint32_t width = j.head.width;
    const uint32_t height = j.head.height;
    if (place.width == 0U || place.height == 0U || place.width > width || place.height > height ||
        place.left > width - place.width || place.top > height - place.height ||
        stride / j.form.to_bytes < place.width) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (place.width == width && place.height == height) {
        return read_pixels(&j, options, pixels, stride);
    }
    part p = {.place = place, .pixels = pixels, .stride = stride, .bytes = j.form.to_bytes};
    const pagella_rows_sink sink = {take_part, &p};
    j.sink = &sink;
    j.above = place.top;
    j.enough = place.top + place.height;
    return read_pixels(&j, options, NULL, (size_t)row);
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
