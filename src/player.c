#include "pagella.h"

#include <stdlib.h>
#include <string.h>

#include "chunks.h"
#include "layout.h"
#include "read.h"

enum {
    FRAME_CHUNK = 26,
    NUMBER = 4, /* bytes in front of the pixels of a later frame */
};

typedef enum dispose {
    LEAVE = 0,
    CLEAR,
    TAKE_BACK,
} dispose;

/* What a file says of a frame. */
typedef struct frame {
    pagella_rectangle place;
    uint32_t time, per_second; /* the first one is a part of the other one of a second */
    dispose dispose;
    bool is_blended;
} frame;

struct pagella_player {
    const uint8_t *file;
    size_t size;
    size_t at; /* of the next chunk */
    pagella_options options; /* its memory is what may still be taken, and never 0 */
    pag_head head;
    pagella_layout layout, canvas_layout;
    pag_shape shape, canvas_shape;
    uint32_t number; /* that the next chunk of the animation has */
    uint32_t count; /* frames that were played */
    uint64_t end; /* of the last one, in milliseconds */
    uint64_t rest, parts; /* and so many of these parts of the next millisecond */
    frame last; /* what is still to be done with its place */
    pagella_status status; /* a failure stays */
    uint8_t *canvas, *kept; /* the whole picture, and what was there before the last frame */
    size_t canvas_row;
    uint32_t pixel; /* bytes in the canvas */
};

pagella_status pagella_player_open(const uint8_t *file, size_t size, const pagella_options *options,
                                   pagella_layout layout, pagella_player **player) {
    if (file == NULL || player == NULL || (unsigned)layout >= PAG_LAYOUTS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (options != NULL && options->memory != 0U && options->memory <= sizeof(pagella_player)) {
        return PAGELLA_TOO_LARGE;
    }
    pagella_player *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    pagella_status status = pag_read_head(file, size, &p->head);
    p->file = file;
    p->size = size;
    p->at = PAG_SIGNATURE;
    p->options = (options != NULL) ? *options : (pagella_options){0};
    p->layout = layout;
    p->shape = pag_shape_of(layout);
    p->canvas_layout = (p->head.bits == 16U) ? PAGELLA_RGBA16 : PAGELLA_RGBA;
    p->canvas_shape = pag_shape_of(p->canvas_layout);
    p->pixel = pag_shape_bytes(&p->canvas_shape);
    p->parts = 1;
    const uint64_t row = (uint64_t)p->head.width * p->pixel;
    if (status == PAGELLA_OK && !pag_layout_holds(&p->shape, &p->head)) {
        status = PAGELLA_UNSUPPORTED;
    }
    /* One canvas is the picture, one what comes back later, and one a frame that is blended. */
    const uint64_t limit = pag_memory_limit(&p->head, options);
    if (status == PAGELLA_OK && p->head.height > (limit - sizeof *p) / 3U / row) {
        status = PAGELLA_TOO_LARGE;
    }
    if (status == PAGELLA_OK) {
        p->canvas_row = (size_t)row;
        p->options.memory = (size_t)(limit - sizeof *p) - p->canvas_row * p->head.height;
        p->canvas = calloc(p->head.height, p->canvas_row);
        status = (p->canvas != NULL) ? PAGELLA_OK : PAGELLA_NO_MEMORY;
    }
    if (status != PAGELLA_OK) {
        pagella_player_close(p);
        return status;
    }
    *player = p;
    return PAGELLA_OK;
}

void pagella_player_close(pagella_player *p) {
    if (p != NULL) {
        free(p->canvas);
        free(p->kept);
        free(p);
    }
}

/* Where row y of a place begins. */
static uint8_t *canvas_at(const pagella_player *p, const pagella_rectangle *r, uint32_t y) {
    return p->canvas + ((size_t)r->top + y) * p->canvas_row + (size_t)r->left * p->pixel;
}

/* Moves a part of the canvas into other memory without gaps, or back. */
static void move_place(const pagella_player *p, const pagella_rectangle *r, uint8_t *kept, bool is_back) {
    const size_t row = (size_t)r->width * p->pixel;
    for (uint32_t y = 0; y < r->height; ++y, kept += row) {
        uint8_t *at = canvas_at(p, r, y);
        memcpy(is_back ? at : kept, is_back ? kept : at, row);
    }
}

/* Bytes of a part of the canvas. */
static size_t place_bytes(const pagella_player *p, const pagella_rectangle *r) {
    return (size_t)r->width * p->pixel * r->height;
}

/* Memory within the limit, or null and why there is none. */
static uint8_t *take(pagella_player *p, size_t size, pagella_status *status) {
    if (size >= p->options.memory) {
        *status = PAGELLA_TOO_LARGE;
        return NULL;
    }
    uint8_t *bytes = malloc((size != 0U) ? size : 1U);
    *status = (bytes != NULL) ? PAGELLA_OK : PAGELLA_NO_MEMORY;
    p->options.memory -= (bytes != NULL) ? size : 0U;
    return bytes;
}

static void give_back(pagella_player *p, uint8_t *bytes, size_t size) {
    p->options.memory += (bytes != NULL) ? size : 0U;
    free(bytes);
}

/* Does with the place of the last frame what that said. */
static void dispose_last(pagella_player *p) {
    const pagella_rectangle *r = &p->last.place;
    if (p->last.dispose == TAKE_BACK) {
        move_place(p, r, p->kept, true);
        give_back(p, p->kept, place_bytes(p, r));
        p->kept = NULL;
    } else if (p->last.dispose == CLEAR) {
        for (uint32_t y = 0; y < r->height; ++y) {
            memset(canvas_at(p, r, y), 0, (size_t)r->width * p->pixel);
        }
    }
}

static bool read_frame_chunk(const pagella_player *p, const uint8_t *chunk, uint32_t length, frame *f) {
    const uint8_t *q = chunk + PAG_CHUNK_HEAD;
    if (length != FRAME_CHUNK || !pag_is_sound(chunk, length) || pag_number(q) != p->number) {
        return false;
    }
    *f = (frame){
        .place = {.width = pag_number(q + 4),
                  .height = pag_number(q + 8),
                  .left = pag_number(q + 12),
                  .top = pag_number(q + 16)},
        .time = pag_pair(q + 20),
        .per_second = pag_pair(q + 22),
        .dispose = (dispose)q[24],
        .is_blended = q[25] == 1U,
    };
    f->per_second = (f->per_second != 0U) ? f->per_second : 100U;
    const pagella_rectangle *r = &f->place;
    return q[24] <= TAKE_BACK && q[25] <= 1U && r->width != 0U && r->height != 0U && r->width <= p->head.width &&
           r->height <= p->head.height && r->left <= p->head.width - r->width && r->top <= p->head.height - r->height;
}

/* Samples of 8 or 16 bits with alpha over others. Colours are mixed as they stand, like browsers do. */
static inline void blend_pixel(const uint32_t from[4], uint32_t to[4], uint32_t most) {
    const uint64_t mine = (uint64_t)from[3] * most;
    const uint64_t theirs = (uint64_t)(most - from[3]) * to[3];
    const uint64_t all = mine + theirs;
    for (uint32_t k = 0; k < 3U; ++k) {
        to[k] = (uint32_t)((from[k] * mine + to[k] * theirs + all / 2U) / all);
    }
    to[3] = (uint32_t)((all + most / 2U) / most);
}

static void blend_row(const uint8_t *from, uint8_t *to, uint32_t width) {
    for (size_t x = 0; x < (size_t)width * 4U; x += 4U) {
        if (from[x + 3U] == 255U) {
            memcpy(to + x, from + x, 4);
        } else if (from[x + 3U] != 0U) {
            const uint32_t a[4] = {from[x], from[x + 1U], from[x + 2U], from[x + 3U]};
            uint32_t b[4] = {to[x], to[x + 1U], to[x + 2U], to[x + 3U]};
            blend_pixel(a, b, 255);
            const uint8_t made[4] = {(uint8_t)b[0], (uint8_t)b[1], (uint8_t)b[2], (uint8_t)b[3]};
            memcpy(to + x, made, 4);
        }
    }
}

static void blend_deep_row(const uint8_t *from, uint8_t *to, uint32_t width) {
    for (size_t x = 0; x < width; ++x, from += 8, to += 8) {
        uint16_t f[4];
        uint16_t t[4];
        memcpy(f, from, 8);
        memcpy(t, to, 8);
        if (f[3] == 65535U) {
            memcpy(to, from, 8);
        } else if (f[3] != 0U) {
            const uint32_t a[4] = {f[0], f[1], f[2], f[3]};
            uint32_t b[4] = {t[0], t[1], t[2], t[3]};
            blend_pixel(a, b, 65535);
            const uint16_t made[4] = {(uint16_t)b[0], (uint16_t)b[1], (uint16_t)b[2], (uint16_t)b[3]};
            memcpy(to, made, 8);
        }
    }
}

/* Draws a frame out of its stream. One that is not blended goes straight to its place. */
static pagella_status draw_frame(pagella_player *p, const frame *f, const uint8_t *data, size_t size) {
    pag_head head = p->head;
    head.width = f->place.width;
    head.height = f->place.height;
    if (!f->is_blended) {
        uint8_t *to = canvas_at(p, &f->place, 0);
        return pag_read_stream(&head, data, size, &p->options, p->canvas_layout, to, p->canvas_row);
    }
    const size_t row = (size_t)head.width * p->pixel;
    pagella_status status;
    uint8_t *made = take(p, row * head.height, &status);
    if (made == NULL) {
        return status;
    }
    status = pag_read_stream(&head, data, size, &p->options, p->canvas_layout, made, row);
    for (uint32_t y = 0; status == PAGELLA_OK && y < head.height; ++y) {
        uint8_t *to = canvas_at(p, &f->place, y);
        if (p->head.bits == 16U) {
            blend_deep_row(made + y * row, to, head.width);
        } else {
            blend_row(made + y * row, to, head.width);
        }
    }
    give_back(p, made, row * head.height);
    return status;
}

/* A chunk of a file, whose length is what the head says, but no more than there is. */
typedef struct chunk {
    const uint8_t *at;
    uint32_t length;
} chunk;

/* The next chunk. A file that ends before it does is cut off. */
static pagella_status look_at_chunk(const pagella_player *p, chunk *c) {
    if (p->size - p->at < PAG_CHUNK_HEAD + PAG_CHUNK_END) {
        return PAGELLA_CUT_OFF;
    }
    *c = (chunk){p->file + p->at, pag_number(p->file + p->at)};
    if (c->length > PAG_CHUNK_MOST) {
        return PAGELLA_DAMAGED;
    }
    return (c->length > p->size - p->at - PAG_CHUNK_HEAD - PAG_CHUNK_END) ? PAGELLA_CUT_OFF : PAGELLA_OK;
}

static void pass_chunk(pagella_player *p, const chunk *c) {
    p->at += (size_t)c->length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
}

/* Goes to the chunk that begins the pixels of the next frame, and reads what stands in front. */
static pagella_status find_frame(pagella_player *p, frame *f, chunk *c) {
    bool has_frame = false;
    for (;;) {
        const pagella_status status = look_at_chunk(p, c);
        if (status != PAGELLA_OK) {
            return status;
        }
        if (pag_is_named(c->at, "fcTL")) {
            if (has_frame || !read_frame_chunk(p, c->at, c->length, f)) {
                return PAGELLA_DAMAGED;
            }
            has_frame = true;
            p->number += 1U;
        } else if (pag_is_named(c->at, "fdAT")) {
            return has_frame ? PAGELLA_OK : PAGELLA_DAMAGED;
        } else if (pag_is_named(c->at, "IDAT")) {
            if (has_frame) {
                return (p->count == 0U) ? PAGELLA_OK : PAGELLA_DAMAGED; /* these are pixels of the first one only */
            }
        } else if (pag_is_named(c->at, "IEND")) {
            return PAGELLA_DAMAGED; /* there are fewer frames than the file says */
        } else if ((c->at[4] & 0x20U) == 0U && p->at > p->head.pixels) {
            return PAGELLA_UNSUPPORTED;
        }
        pass_chunk(p, c);
    }
}

/* Passes the chunks of a frame, checks them, and counts what they hold. Other chunks may stand between them. */
static pagella_status pass_frame(pagella_player *p, size_t *size) {
    *size = 0;
    for (;;) {
        chunk c;
        const pagella_status status = look_at_chunk(p, &c);
        if (status != PAGELLA_OK) {
            return status;
        }
        if (pag_is_named(c.at, "fcTL") || pag_is_named(c.at, "IEND")) {
            return PAGELLA_OK;
        }
        if (pag_is_named(c.at, "fdAT")) {
            if (c.length < NUMBER || !pag_is_sound(c.at, c.length) || pag_number(c.at + PAG_CHUNK_HEAD) != p->number) {
                return PAGELLA_DAMAGED;
            }
            *size += c.length - NUMBER;
            p->number += 1U;
        }
        pass_chunk(p, &c);
    }
}

/* Joins what the chunks of a frame hold, which end where the player is now. */
static void join_frame(const pagella_player *p, const uint8_t *at, uint8_t *to) {
    for (const uint8_t *end = p->file + p->at; at < end;) {
        const size_t length = pag_number(at);
        if (pag_is_named(at, "fdAT")) {
            memcpy(to, at + PAG_CHUNK_HEAD + NUMBER, length - NUMBER);
            to += length - NUMBER;
        }
        at += length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
}

/* Over an empty picture a frame changes nothing where it is clear, and is itself elsewhere. */
static void blend_first(pagella_player *p) {
    static const uint8_t none[8];
    const size_t alpha = p->pixel / 4U;
    const size_t size = p->canvas_row * p->head.height;
    for (size_t i = 0; i < size; i += p->pixel) {
        if (memcmp(p->canvas + i + 3U * alpha, none, alpha) == 0) {
            memcpy(p->canvas + i, none, p->pixel);
        }
    }
}

static pagella_status read_pixels(pagella_player *p, const frame *f, const chunk *c) {
    if (pag_is_named(c->at, "IDAT")) {
        if (f->place.width != p->head.width || f->place.height != p->head.height) {
            return PAGELLA_DAMAGED;
        }
        const pagella_status first =
            pagella_read(p->file, p->size, &p->options, p->canvas_layout, p->canvas, p->canvas_row);
        if (first == PAGELLA_OK && f->is_blended) {
            blend_first(p);
        }
        return first;
    }
    size_t size = 0;
    pagella_status status = pass_frame(p, &size);
    if (status == PAGELLA_OK && f->dispose == TAKE_BACK) {
        p->kept = take(p, place_bytes(p, &f->place), &status);
        if (status == PAGELLA_OK) {
            move_place(p, &f->place, p->kept, false);
        }
    }
    uint8_t *data = (status == PAGELLA_OK) ? take(p, size, &status) : NULL;
    if (data != NULL) {
        join_frame(p, c->at, data);
        status = draw_frame(p, f, data, size);
    }
    give_back(p, data, size);
    return status;
}

static pagella_rectangle join_places(const pagella_rectangle *a, const pagella_rectangle *b) {
    const uint32_t left = (a->left < b->left) ? a->left : b->left;
    const uint32_t top = (a->top < b->top) ? a->top : b->top;
    const uint32_t right = (a->left + a->width > b->left + b->width) ? a->left + a->width : b->left + b->width;
    const uint32_t bottom = (a->top + a->height > b->top + b->height) ? a->top + a->height : b->top + b->height;
    return (pagella_rectangle){.left = left, .top = top, .width = right - left, .height = bottom - top};
}

/* Gives the caller what may have changed. */
static void show_place(const pagella_player *p, const pagella_rectangle *r, uint8_t *pixels, size_t stride) {
    const size_t left = (size_t)r->left * pag_shape_bytes(&p->shape);
    for (uint32_t y = 0; y < r->height; ++y) {
        uint8_t *to = pixels + ((size_t)r->top + y) * stride + left;
        pag_shape_convert(&p->canvas_shape, canvas_at(p, r, y), r->width, &p->shape, to);
    }
}

/* When the last frame ends, to the nearest millisecond, and up from a half on. */
static uint64_t end_of(const pagella_player *p) {
    return p->end + (p->rest >= p->parts - p->rest ? 1U : 0U);
}

/* Counts in parts of a millisecond that the next time needs, too. Beyond 32 bits it rounds to the nearest part. */
static void change_parts(pagella_player *p, uint32_t per_second) {
    uint64_t a = p->parts;
    uint64_t b = per_second;
    while (b != 0U) {
        const uint64_t rest = a % b;
        a = b;
        b = rest;
    }
    uint64_t parts = p->parts / a * per_second;
    parts = (parts <= UINT32_MAX) ? parts : UINT32_MAX / per_second * per_second;
    p->rest = (p->rest * parts + p->parts / 2U) / p->parts;
    p->parts = parts;
}

/* Times are rounded where frames end, so that they never drift. */
static void tell_time(pagella_player *p, const frame *f, pagella_shown *shown) {
    shown->start = end_of(p);
    change_parts(p, f->per_second);
    p->rest += (uint64_t)f->time * 1000U * (p->parts / f->per_second);
    p->end += p->rest / p->parts;
    p->rest %= p->parts;
    shown->milliseconds = (uint32_t)(end_of(p) - shown->start);
}

/* Whether no more frames follow the last one. What else stands there does not matter, nor does a missing end. */
static bool is_over(pagella_player *p) {
    chunk c;
    while (look_at_chunk(p, &c) == PAGELLA_OK && !pag_is_named(c.at, "IEND")) {
        if (pag_is_named(c.at, "fcTL") || pag_is_named(c.at, "fdAT")) {
            return false;
        }
        pass_chunk(p, &c);
    }
    return true;
}

static pagella_status next_frame(pagella_player *p, frame *f) {
    const pagella_rectangle all = {.width = p->head.width, .height = p->head.height};
    if (p->head.frames == 0U) { /* a still picture */
        *f = (frame){.place = all, .per_second = 1};
        return pagella_read(p->file, p->size, &p->options, p->canvas_layout, p->canvas, p->canvas_row);
    }
    chunk c;
    dispose_last(p);
    const pagella_status status = find_frame(p, f, &c);
    if (status != PAGELLA_OK) {
        return status;
    }
    if (p->count == 0U && f->dispose == TAKE_BACK) {
        f->dispose = CLEAR;
    }
    return read_pixels(p, f, &c);
}

pagella_status pagella_player_next(pagella_player *p, uint8_t *pixels, size_t stride, pagella_shown *shown) {
    if (p == NULL || pixels == NULL || shown == NULL || stride / pag_shape_bytes(&p->shape) < p->head.width) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (p->status != PAGELLA_OK) {
        return p->status;
    }
    const uint32_t frames = (p->head.frames != 0U) ? p->head.frames : 1U;
    if (p->count == frames) {
        if (p->head.frames != 0U && !is_over(p)) {
            p->status = PAGELLA_DAMAGED; /* there are more frames than the file says */
            return p->status;
        }
        *shown = (pagella_shown){.is_end = true, .start = end_of(p)};
        return PAGELLA_OK;
    }
    frame f;
    p->status = next_frame(p, &f);
    if (p->status != PAGELLA_OK) {
        return p->status;
    }
    *shown = (pagella_shown){.changed = f.place};
    if (p->count == 0U) {
        shown->changed = (pagella_rectangle){.width = p->head.width, .height = p->head.height};
    } else if (p->last.dispose != LEAVE) {
        shown->changed = join_places(&f.place, &p->last.place);
    }
    tell_time(p, &f, shown);
    show_place(p, &shown->changed, pixels, stride);
    p->last = f;
    p->count += 1U;
    return PAGELLA_OK;
}
