#include "pagella.h"

#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "chunks.h"
#include "deflate.h"
#include "extras.h"
#include "pool.h"
#include "rows_out.h"
#include "sums.h"
#include "threads.h"

enum {
    PIECE_BYTES = 256 * 1024,
    HEAD_ROOM = 1200, /* signature, size, colours and the like */
    MOST_SIDE = 0x7FFFFFFF,
};

/* A piece that is done before the ones in front of it. */
typedef struct piece {
    uint8_t *bytes;
    size_t size;
} piece;

typedef struct job {
    const pagella_picture *picture;
    pag_plan plan;
    const pagella_extras *extras;
    uint32_t piece_rows, count;
    size_t line; /* bytes of a row and its filter */
    uint8_t *memory; /* for each thread its share of it */
    size_t share;
    pag_deflate *coders[PAG_MOST_THREADS];
    uint32_t *adlers; /* of each piece */
    pthread_mutex_t lock; /* guards the rest */
    piece *waiting; /* for each piece */
    uint32_t next; /* the piece that the file goes on with */
    uint8_t *file;
    size_t size, room;
    bool has_failed; /* memory ran out */
} job;

static size_t write_colours(const pag_plan *l, uint8_t *to) {
    uint8_t *p = to + PAG_CHUNK_HEAD;
    uint32_t clear = 0; /* those that have an alpha stand in front */
    for (uint32_t i = 0; i < l->colour_count; ++i) {
        const uint32_t c = l->colours[i];
        p[3U * i] = (uint8_t)c;
        p[3U * i + 1U] = (uint8_t)(c >> 8U);
        p[3U * i + 2U] = (uint8_t)(c >> 16U);
        clear += (c >> 24U != 255U) ? 1U : 0U;
    }
    size_t size = pag_end_chunk(to, "PLTE", (size_t)l->colour_count * 3U);
    if (clear != 0U) {
        p = to + size + PAG_CHUNK_HEAD;
        for (uint32_t i = 0; i < clear; ++i) {
            p[i] = (uint8_t)(l->colours[i] >> 24U);
        }
        size += pag_end_chunk(to + size, "tRNS", clear);
    }
    return size;
}

/* False when memory runs out. */
static bool write_head(job *j) {
    static const uint8_t signature[PAG_SIGNATURE] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const pag_plan *l = &j->plan;
    uint8_t *to = j->file;
    memcpy(to, signature, PAG_SIGNATURE);
    to += PAG_SIGNATURE;
    uint8_t *p = to + PAG_CHUNK_HEAD;
    pag_store_number(p, j->picture->width);
    pag_store_number(p + 4, j->picture->height);
    const uint8_t rest[5] = {(uint8_t)l->bits, (uint8_t)l->kind, 0, 0, 0};
    memcpy(p + 8, rest, sizeof rest);
    to += pag_end_chunk(to, "IHDR", 13);
    size_t size = 0;
    if (!pag_extras_write(j->extras, to, &size)) {
        return false;
    }
    to += size;
    if (l->kind == PAG_INDEXED) {
        to += write_colours(l, to);
    }
    if (j->count > 1U) {
        pag_store_number(to + PAG_CHUNK_HEAD, j->piece_rows);
        to += pag_end_chunk(to, PAG_PIECES_NAME, 4);
    }
    j->size = (size_t)(to - j->file);
    return true;
}

static bool append(job *j, const uint8_t *bytes, size_t size) {
    if (j->room - j->size < size) {
        const size_t room = j->room + j->room / 2U + size;
        uint8_t *file = realloc(j->file, room);
        if (file == NULL) {
            return false;
        }
        j->file = file;
        j->room = room;
    }
    memcpy(j->file + j->size, bytes, size);
    j->size += size;
    return true;
}

/* Hands over a piece: to the file when it is its turn, with all that wait for it. */
static void hand_over(job *j, uint32_t index, const uint8_t *bytes, size_t size) {
    pthread_mutex_lock(&j->lock);
    if (j->next != index) {
        piece *w = &j->waiting[index];
        w->bytes = malloc(size);
        w->size = size;
        if (w->bytes != NULL) {
            memcpy(w->bytes, bytes, size);
        } else {
            j->has_failed = true;
        }
    } else {
        j->has_failed = !append(j, bytes, size) || j->has_failed;
        for (j->next += 1U; j->next < j->count && j->waiting[j->next].bytes != NULL; j->next += 1U) {
            piece *w = &j->waiting[j->next];
            j->has_failed = !append(j, w->bytes, w->size) || j->has_failed;
            free(w->bytes);
            w->bytes = NULL;
        }
    }
    pthread_mutex_unlock(&j->lock);
}

static size_t lines_room(const job *j) {
    return PAG_DEFLATE_AROUND + j->piece_rows * j->line + PAG_DEFLATE_AROUND;
}

static size_t coded_room(const job *j) {
    return PAG_CHUNK_HEAD + PAG_ZLIB_HEAD + pag_deflate_bound(j->piece_rows * j->line) + PAG_CHUNK_END;
}

static void piece_task(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const bool is_last = index + 1U == j->count;
    const uint32_t y = index * j->piece_rows;
    const uint32_t rows = is_last ? j->picture->height - y : j->piece_rows;
    uint8_t *bytes = j->memory + worker * j->share + PAG_DEFLATE_AROUND;
    uint8_t *chunk = bytes - PAG_DEFLATE_AROUND + lines_room(j);
    uint8_t *row = chunk + coded_room(j);
    pag_rows_filter(&j->plan, j->picture->pixels + y * j->picture->stride, j->picture->stride, rows, bytes, row);
    uint8_t *to = chunk + PAG_CHUNK_HEAD;
    if (index == 0U) { /* a window of 32 KiB, coded quickly */
        *to++ = 0x78;
        *to++ = 0x01;
    }
    const pag_lines lines = {.bytes = bytes, .size = rows * j->line, .line = j->line, .step = j->plan.step};
    to += pag_deflate_piece(j->coders[worker], &lines, is_last, to);
    j->adlers[index] = pag_adler(1, bytes, lines.size);
    if (j->count == 1U) {
        pag_store_number(to, j->adlers[0]);
        to += PAG_ADLER;
    }
    hand_over(j, index, chunk, pag_end_chunk(chunk, "IDAT", (size_t)(to - chunk) - PAG_CHUNK_HEAD));
}

/* The checksum of all pieces, in a chunk of its own so that none of them has to wait, and the end. */
static bool write_end(job *j) {
    uint8_t end[PAG_CHUNK_HEAD + PAG_ADLER + PAG_CHUNK_END + PAG_CHUNK_HEAD + PAG_CHUNK_END];
    size_t size = 0;
    if (j->count > 1U) {
        uint32_t adler = 1;
        for (uint32_t i = 0; i < j->count; ++i) {
            const uint32_t y = i * j->piece_rows;
            const uint32_t left = j->picture->height - y;
            const uint32_t rows = (left < j->piece_rows) ? left : j->piece_rows;
            adler = pag_adler_join(adler, j->adlers[i], (uint64_t)rows * j->line);
        }
        pag_store_number(end + PAG_CHUNK_HEAD, adler);
        size = pag_end_chunk(end, "IDAT", PAG_ADLER);
    }
    size += pag_end_chunk(end + size, "IEND", 0);
    return append(j, end, size);
}

static bool write_pieces(job *j, uint32_t threads) {
    pag_pool *pool = pag_pool_open(threads);
    bool is_fine = pool != NULL;
    for (uint32_t i = 0; is_fine && i < pag_pool_threads(pool); ++i) {
        j->coders[i] = pag_deflate_new(j->piece_rows * j->line);
        is_fine = j->coders[i] != NULL;
    }
    is_fine = is_fine && write_head(j);
    if (is_fine) {
        pag_pool_run(pool, j->count, piece_task, j);
    }
    pag_pool_close(pool);
    for (uint32_t i = 0; i < threads; ++i) {
        pag_deflate_free(j->coders[i]);
    }
    return is_fine && !j->has_failed && write_end(j);
}

static pagella_status write_file(job *j, uint32_t asked) {
    const uint32_t height = j->picture->height;
    j->line = j->plan.row_bytes + 1U;
    const size_t rows = PIECE_BYTES / j->line;
    j->piece_rows = (rows == 0U) ? 1U : (rows < height) ? (uint32_t)rows : height;
    j->count = (height - 1U) / j->piece_rows + 1U;
    j->share = (lines_room(j) + coded_room(j) + pag_rows_room(&j->plan) + 63U) & ~(size_t)63U;
    const uint32_t threads = pag_threads_for((uint64_t)height * j->line, asked, j->count);
    j->room = HEAD_ROOM + pag_extras_bound(j->extras) + coded_room(j);
    j->file = malloc(j->room);
    j->memory = malloc(threads * j->share);
    j->waiting = calloc(j->count, sizeof *j->waiting);
    j->adlers = malloc(j->count * sizeof *j->adlers);
    const bool is_fine = j->file != NULL && j->memory != NULL && j->waiting != NULL && j->adlers != NULL;
    if (is_fine) {
        memset(j->memory, 0, PAG_DEFLATE_AROUND);
    }
    const bool is_written = is_fine && write_pieces(j, threads);
    for (uint32_t i = 0; j->waiting != NULL && i < j->count; ++i) {
        free(j->waiting[i].bytes);
    }
    free(j->adlers);
    free(j->waiting);
    free(j->memory);
    return is_written ? PAGELLA_OK : PAGELLA_NO_MEMORY;
}

/* False when memory runs out. */
static bool make_plan(job *j) {
    const pagella_picture *a = j->picture;
    uint8_t *room = pag_is_deep(a->layout) ? malloc((size_t)a->width * 4U) : NULL;
    if (pag_is_deep(a->layout) && room == NULL) {
        return false;
    }
    const pag_shape shape = pag_shape_of(a->layout);
    const bool has_profile = j->extras != NULL && j->extras->icc_size != 0U;
    pag_plan_begin(&j->plan, a->layout, a->width);
    pag_plan_look(&j->plan, a->pixels, a->stride, a->height, room);
    pag_plan_end(&j->plan, !has_profile                ? PAG_NO_PROFILE
                           : pag_shape_is_grey(&shape) ? PAG_GREY_PROFILE
                                                       : PAG_RGB_PROFILE);
    free(room);
    return true;
}

pagella_status pagella_write(const pagella_picture *picture, const pagella_options *options, uint8_t **file,
                             size_t *size) {
    if (picture == NULL || file == NULL || size == NULL || picture->pixels == NULL || picture->width == 0U ||
        picture->height == 0U || (unsigned)picture->layout >= PAG_LAYOUTS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pag_shape shape = pag_shape_of(picture->layout);
    const pagella_extras *extras = (options != NULL) ? options->extras : NULL;
    if (picture->stride / pag_shape_bytes(&shape) < picture->width ||
        !pag_extras_are_sound(extras, pag_shape_is_grey(&shape))) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (picture->width > MOST_SIDE / 8 || picture->height > MOST_SIDE ||
        (extras != NULL && pag_extras_bound(extras) == 0U)) {
        return PAGELLA_TOO_LARGE;
    }
    job *j = calloc(1, sizeof *j);
    if (j == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    j->extras = extras;
    j->picture = picture;
    pthread_mutex_init(&j->lock, NULL);
    const pagella_status status =
        make_plan(j) ? write_file(j, (options != NULL) ? options->threads : 0U) : PAGELLA_NO_MEMORY;
    pthread_mutex_destroy(&j->lock);
    if (status == PAGELLA_OK) {
        uint8_t *shorter = realloc(j->file, j->size);
        *file = (shorter != NULL) ? shorter : j->file;
        *size = j->size;
    } else {
        free(j->file);
    }
    free(j);
    return status;
}
