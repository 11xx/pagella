#include "pieces_out.h"

#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "deflate.h"
#include "pool.h"
#include "sums.h"
#include "threads.h"

enum {
    PIECE_BYTES = 256 * 1024, /* at least, */
    LARGE_PIECE_BYTES = 1024 * 1024, /* and at most, or when size counts more than time */
    GIVEN_BYTES = 4 * 1024 * 1024, /* most pixels of a source in a piece, which can be 64 times its rows in the file */
    PIECES = 16, /* large pictures have at least so many, enough for threads */
    SLOWER = 2, /* writing takes longer than reading, so a thread pays for so many times fewer bytes */
    WAITING = 4, /* pieces for each thread that may be done before the ones in front of them */
    NUMBER = 4, /* bytes in front of the pixels of a later frame */
};

/* A piece that is done. */
typedef struct piece {
    const uint8_t *bytes;
    size_t size;
    uint8_t *copy; /* the same, to be freed; null for a place in the ring that is free */
    uint32_t adler;
    uint32_t rows;
} piece;

typedef struct job {
    const pag_pieces *p;
    uint32_t piece_rows, count;
    size_t line; /* bytes of a row and its filter */
    size_t given; /* bytes of a row from a source */
    uint8_t *memory; /* for each thread its share of it */
    size_t share;
    pag_deflate *coders[PAG_MOST_THREADS];
    pthread_mutex_t source_lock; /* guards the source and the next line */
    uint32_t read; /* pieces */
    pthread_mutex_t lock; /* guards the rest and the sink */
    pthread_cond_t moved;
    piece *waiting; /* a ring of those behind the next one */
    uint32_t places;
    uint32_t next; /* the piece that the file goes on with */
    uint32_t adler;
    pagella_status status;
} job;

/* The first failure counts, and ends all work. */
static void fail(job *j, pagella_status status) {
    pthread_mutex_lock(&j->lock);
    j->status = (j->status == PAGELLA_OK) ? status : j->status;
    pthread_cond_broadcast(&j->moved);
    pthread_mutex_unlock(&j->lock);
}

static bool goes_on(job *j) {
    pthread_mutex_lock(&j->lock);
    const bool is_fine = j->status == PAGELLA_OK;
    pthread_mutex_unlock(&j->lock);
    return is_fine;
}

/* Gives the next piece to the sink. */
static void give(job *j, const piece *p) {
    if (!j->p->sink.write(j->p->sink.context, p->bytes, p->size)) {
        j->status = j->p->sink_failure;
        return;
    }
    j->adler = pag_adler_join(j->adler, p->adler, (uint64_t)p->rows * j->line);
    j->next += 1U;
}

/* Takes a piece when it is its turn, with all that wait for it. Others are copied, or wait if they are far ahead. */
static void hand_over(job *j, uint32_t index, const piece *p) {
    pthread_mutex_lock(&j->lock);
    while (j->status == PAGELLA_OK && index - j->next >= j->places) {
        pthread_cond_wait(&j->moved, &j->lock);
    }
    if (j->status == PAGELLA_OK && index != j->next) {
        uint8_t *copy = malloc(p->size);
        if (copy != NULL) {
            memcpy(copy, p->bytes, p->size);
            piece *w = &j->waiting[index % j->places];
            *w = (piece){.bytes = copy, .size = p->size, .copy = copy, .adler = p->adler, .rows = p->rows};
            pthread_mutex_unlock(&j->lock);
            return;
        }
        while (j->status == PAGELLA_OK && index != j->next) {
            pthread_cond_wait(&j->moved, &j->lock);
        }
    }
    if (j->status == PAGELLA_OK) {
        give(j, p);
        for (piece *w = &j->waiting[j->next % j->places]; j->status == PAGELLA_OK && w->copy != NULL;
             w = &j->waiting[j->next % j->places]) {
            give(j, w);
            free(w->copy);
            w->copy = NULL;
        }
        pthread_cond_broadcast(&j->moved);
    }
    pthread_mutex_unlock(&j->lock);
}

static uint32_t rows_of(const job *j, uint32_t index) {
    const uint32_t y = index * j->piece_rows;
    return (index + 1U == j->count) ? j->p->height - y : j->piece_rows;
}

/*
 * What each thread has: rows of the file, a room, one or two chunks, and rows of a source. All have spare bytes. Their
 * sum can be larger than the memory of a machine with 32 bits.
 */
static uint64_t lines_room(const job *j) {
    return PAG_DEFLATE_AROUND + (uint64_t)j->piece_rows * j->line + PAG_DEFLATE_AROUND;
}

static uint64_t coded_room(const job *j) {
    return PAG_CHUNK_HEAD + NUMBER + PAG_ZLIB_HEAD + (uint64_t)pag_deflate_bound(j->piece_rows * j->line) + PAG_ADLER +
           PAG_CHUNK_END;
}

/* Has the source give the next rows, which may be those of another piece than the pool thought. */
static bool read_source(job *j, uint32_t *index, uint8_t *to) {
    const pagella_rows *source = j->p->source;
    pthread_mutex_lock(&j->source_lock);
    *index = j->read++;
    bool is_fine = goes_on(j);
    if (is_fine && !source->read(source->context, *index * j->piece_rows, rows_of(j, *index), to, j->given)) {
        fail(j, PAGELLA_SOURCE_FAILED);
        is_fine = false;
    }
    pthread_mutex_unlock(&j->source_lock);
    return is_fine;
}

/* Codes a piece behind the head of its chunk, and gives the size of the chunk. */
static size_t code_piece(job *j, uint32_t worker, uint32_t index, const pag_lines *lines, uint8_t *chunk,
                         uint32_t adler) {
    const pag_pieces *p = j->p;
    uint8_t *to = chunk + PAG_CHUNK_HEAD;
    if (p->is_later_frame) {
        pag_store_number(to, p->number + index);
        to += NUMBER;
    }
    if (index == 0U) { /* a window of 32 KiB, coded quickly */
        *to++ = 0x78;
        *to++ = 0x01;
    }
    to += pag_deflate_piece(j->coders[worker], lines, index + 1U == j->count, to);
    if (j->count == 1U) {
        pag_store_number(to, adler);
        to += PAG_ADLER;
    }
    return pag_end_chunk(chunk, p->is_later_frame ? "fdAT" : "IDAT", (size_t)(to - chunk) - PAG_CHUNK_HEAD);
}

/* Filters and codes rows in a way. False when a pixel has a colour that the plan has not seen. */
static bool code_rows(job *j, uint32_t worker, uint32_t index, pag_way way, const uint8_t *pixels, uint8_t *chunk,
                      piece *coded) {
    const pag_pieces *p = j->p;
    uint8_t *bytes = j->memory + worker * j->share + PAG_DEFLATE_AROUND;
    uint8_t *room = bytes - PAG_DEFLATE_AROUND + lines_room(j);
    const uint32_t rows = rows_of(j, index);
    if (!pag_rows_filter(p->plan, way, pixels, (p->source != NULL) ? j->given : p->stride, rows, bytes, room)) {
        return false;
    }
    const pag_lines lines = {.bytes = bytes, .size = rows * j->line, .line = j->line, .step = p->plan->step};
    const uint32_t adler = pag_adler(1, bytes, lines.size);
    const size_t size = code_piece(j, worker, index, &lines, chunk, adler);
    *coded = (piece){.bytes = chunk, .size = size, .adler = adler, .rows = rows};
    return true;
}

static void piece_task(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const pag_pieces *p = j->p;
    uint8_t *chunk = j->memory + worker * j->share + lines_room(j) + pag_rows_room(p->plan);
    uint8_t *other = chunk + coded_room(j);
    uint8_t *given = other + (p->is_thorough ? coded_room(j) : 0U);
    if (p->source != NULL ? !read_source(j, &index, given) : !goes_on(j)) {
        return;
    }
    const uint8_t *pixels = (p->source != NULL) ? given : p->pixels + (size_t)index * j->piece_rows * p->stride;
    piece coded;
    bool is_fine =
        code_rows(j, worker, index, p->is_thorough ? PAG_NO_FILTERS : PAG_QUICK_FILTERS, pixels, chunk, &coded);
    if (is_fine && p->is_thorough && p->plan->bits >= 8U && p->plan->kind != PAG_INDEXED) {
        piece filtered;
        is_fine = code_rows(j, worker, index, PAG_ALIKE_FILTERS, pixels, other, &filtered);
        coded = (is_fine && filtered.size < coded.size) ? filtered : coded;
    }
    if (!is_fine) {
        fail(j, PAGELLA_BAD_ARGUMENT);
        return;
    }
    hand_over(j, index, &coded);
}

static bool give_chunk(const pag_pieces *p, uint8_t *chunk, const char *name, size_t length) {
    return p->sink.write(p->sink.context, chunk, pag_end_chunk(chunk, name, length));
}

/* The checksum of all pieces has a chunk of its own, so that none of them has to wait. */
static bool give_checksum(const job *j) {
    const pag_pieces *p = j->p;
    uint8_t chunk[PAG_CHUNK_HEAD + NUMBER + PAG_ADLER + PAG_CHUNK_END];
    uint8_t *to = chunk + PAG_CHUNK_HEAD;
    if (p->is_later_frame) {
        pag_store_number(to, p->number + j->count);
        to += NUMBER;
    }
    pag_store_number(to, j->adler);
    return give_chunk(p, chunk, p->is_later_frame ? "fdAT" : "IDAT", (size_t)(to - chunk) + PAG_ADLER - PAG_CHUNK_HEAD);
}

static pagella_status run(job *j, pag_pool *pool) {
    const pag_pieces *p = j->p;
    for (uint32_t i = 0; i < pag_pool_threads(pool); ++i) {
        j->coders[i] = pag_deflate_new(j->piece_rows * j->line, p->is_thorough);
        if (j->coders[i] == NULL) {
            return PAGELLA_NO_MEMORY;
        }
    }
    uint8_t chunk[PAG_CHUNK_HEAD + 4 + PAG_CHUNK_END];
    pag_store_number(chunk + PAG_CHUNK_HEAD, j->piece_rows);
    if (j->count > 1U && !p->is_later_frame && !give_chunk(p, chunk, PAG_PIECES_NAME, 4)) {
        return p->sink_failure;
    }
    pag_pool_run(pool, j->count, piece_task, j);
    if (j->status == PAGELLA_OK && j->count > 1U && !give_checksum(j)) {
        j->status = p->sink_failure;
    }
    return j->status;
}

/* Large pieces make files smaller, but give threads less to share. */
static size_t bytes_of_piece(const pag_pieces *p, uint64_t all) {
    if (p->is_thorough || all / PIECES >= LARGE_PIECE_BYTES) {
        return LARGE_PIECE_BYTES;
    }
    return (all / PIECES > PIECE_BYTES) ? (size_t)(all / PIECES) : PIECE_BYTES;
}

pagella_status pag_pieces_write(const pag_pieces *p, uint32_t *chunks) {
    job j = {.p = p, .line = p->plan->row_bytes + 1U, .adler = 1};
    size_t rows = bytes_of_piece(p, (uint64_t)p->height * j.line) / j.line;
    if (p->source != NULL) {
        const pag_shape shape = pag_shape_of(p->source->layout);
        j.given = (size_t)p->source->width * pag_shape_bytes(&shape);
        rows = (rows < GIVEN_BYTES / j.given) ? rows : GIVEN_BYTES / j.given;
    }
    j.piece_rows = (rows == 0U) ? 1U : (rows < p->height) ? (uint32_t)rows : p->height;
    j.count = (p->height - 1U) / j.piece_rows + 1U;
    const uint64_t coded = coded_room(&j) * (p->is_thorough ? 2U : 1U);
    const uint64_t given = (uint64_t)j.piece_rows * j.given;
    const uint64_t share = lines_room(&j) + pag_rows_room(p->plan) + coded + given + 2U * PAG_DEFLATE_AROUND;
    const uint32_t threads = pag_threads_for(SLOWER * (uint64_t)p->height * j.line, p->threads, j.count);
    if (share > SIZE_MAX / threads) {
        return PAGELLA_NO_MEMORY;
    }
    j.share = (size_t)share & ~(size_t)(PAG_DEFLATE_AROUND - 1);
    j.places = threads * WAITING;
    j.memory = malloc(threads * j.share);
    j.waiting = calloc(j.places, sizeof *j.waiting);
    pag_pool *pool = (j.memory != NULL && j.waiting != NULL) ? pag_pool_open(threads) : NULL;
    pagella_status status = PAGELLA_NO_MEMORY;
    if (pool != NULL) {
        memset(j.memory, 0, PAG_DEFLATE_AROUND);
        pthread_mutex_init(&j.lock, NULL);
        pthread_mutex_init(&j.source_lock, NULL);
        pthread_cond_init(&j.moved, NULL);
        status = run(&j, pool);
        pag_pool_close(pool);
        pthread_cond_destroy(&j.moved);
        pthread_mutex_destroy(&j.source_lock);
        pthread_mutex_destroy(&j.lock);
    }
    for (uint32_t i = 0; i < threads; ++i) {
        pag_deflate_free(j.coders[i]);
    }
    for (uint32_t i = 0; j.waiting != NULL && i < j.places; ++i) {
        free(j.waiting[i].copy);
    }
    free(j.waiting);
    free(j.memory);
    if (status == PAGELLA_OK && chunks != NULL) {
        *chunks = j.count + (j.count > 1U ? 1U : 0U);
    }
    return status;
}
