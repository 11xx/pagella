#include "pagella.h"

#include <stdlib.h>
#include <string.h>

#include "extras.h"
#include "head_out.h"

enum {
    PIXEL = 4,
    MOST_LOOPS = 0x7FFFFFFF,
    CONTROL_SIZE = PAG_CHUNK_HEAD + 26 + PAG_CHUNK_END, /* of the chunk in front of each frame */
    MOST_TIME = 65535, /* and so many parts of a second */
};

/* How all frames say that a pixel stays as it was. Each way can say more than the one before, and takes more bytes. */
typedef enum way {
    BY_INDEX = 0, /* with a colour of its own among up to 256 */
    BY_KEY, /* with a red, green and blue that no pixel has */
    BY_ALPHA,
} way;

/* Red, green, blue and alpha of a colour that pictures hardly ever have. */
static const uint8_t key[PIXEL] = {1, 254, 3, 255};

struct pagella_animation_writer {
    pagella_animation animation;
    uint32_t threads;
    bool is_read_often;
    pag_buffer extras; /* their chunks */
    way way;
    bool has_holes; /* some frame leaves pixels as they were */
    pag_plan plan; /* knows the colours of all frames, as long as they are few */
    uint8_t *now, *before; /* pictures of red, green, blue and alpha without gaps */
    uint8_t *part; /* of the picture with holes in it */
    pag_buffer body; /* the chunks of all frames */
    size_t last; /* where the last frame begins there */
    uint64_t milliseconds; /* that it lasts */
    uint32_t frames, number; /* so many there are, and numbered chunks */
    pagella_status status; /* a failure stays */
};

void pagella_animation_writer_close(pagella_animation_writer *w) {
    if (w != NULL) {
        free(w->extras.bytes);
        free(w->now);
        free(w->before);
        free(w->part);
        free(w->body.bytes);
        free(w);
    }
}

static pagella_animation_writer *make_writer(const pagella_animation *animation, uint32_t threads, bool is_read_often) {
    pagella_animation_writer *w = calloc(1, sizeof *w);
    const size_t size = (size_t)animation->width * PIXEL * animation->height;
    if (w == NULL) {
        return NULL;
    }
    w->animation = *animation;
    w->threads = threads;
    w->is_read_often = is_read_often;
    w->now = malloc(size);
    w->before = malloc(size);
    w->part = malloc(size);
    pag_plan_begin(&w->plan, PAGELLA_RGBA, animation->width);
    if (w->now == NULL || w->before == NULL || w->part == NULL) {
        pagella_animation_writer_close(w);
        return NULL;
    }
    return w;
}

pagella_status pagella_animation_writer_open(const pagella_animation *animation, const pagella_options *options,
                                             pagella_animation_writer **writer) {
    if (animation == NULL || writer == NULL || animation->loops > MOST_LOOPS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pagella_extras *extras = (options != NULL) ? options->extras : NULL;
    const pagella_status status = pag_check_write(animation->width, animation->height, PAGELLA_RGBA, extras);
    if (status != PAGELLA_OK) {
        return status;
    }
    if (animation->height > SIZE_MAX / PIXEL / animation->width) {
        return PAGELLA_TOO_LARGE;
    }
    pagella_animation_writer *w =
        make_writer(animation, (options != NULL) ? options->threads : 0U, options != NULL && options->is_read_often);
    if (w == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    if (!pag_extras_write(extras, &w->extras)) {
        pagella_animation_writer_close(w);
        return PAGELLA_NO_MEMORY;
    }
    *writer = w;
    return PAGELLA_OK;
}

static uint8_t *pixel_at(const pagella_animation_writer *w, uint8_t *picture, uint32_t x, uint32_t y) {
    return picture + ((size_t)y * w->animation.width + x) * PIXEL;
}

/* The smallest rectangle around all that has changed. False when nothing has. */
static bool find_change(const pagella_animation_writer *w, pagella_rectangle *r) {
    const uint32_t width = w->animation.width;
    const size_t row = (size_t)width * PIXEL;
    uint32_t left = width;
    uint32_t right = 0;
    uint32_t top = w->animation.height;
    uint32_t bottom = 0;
    for (uint32_t y = 0; y < w->animation.height; ++y) {
        const uint8_t *a = w->now + y * row;
        const uint8_t *b = w->before + y * row;
        if (memcmp(a, b, row) == 0) {
            continue;
        }
        top = (top < y) ? top : y;
        bottom = y + 1U;
        uint32_t x = 0;
        while (x < left && memcmp(a + (size_t)x * PIXEL, b + (size_t)x * PIXEL, PIXEL) == 0) {
            x += 1U;
        }
        left = x;
        x = width;
        while (x > right && memcmp(a + (size_t)x * PIXEL - PIXEL, b + (size_t)x * PIXEL - PIXEL, PIXEL) == 0) {
            x -= 1U;
        }
        right = x;
    }
    *r = (pagella_rectangle){.left = left, .top = top, .width = right - left, .height = bottom - top};
    return bottom != 0U;
}

/* Whether the way that the frames go can say all pixels of a part. */
static bool can_say(pagella_animation_writer *w, const pagella_rectangle *r) {
    const size_t stride = (size_t)w->animation.width * PIXEL;
    if (w->way == BY_INDEX) {
        w->plan.width = r->width;
        pag_plan_look(&w->plan, pixel_at(w, w->now, r->left, r->top), stride, r->height, NULL);
        return w->plan.has_few_colours;
    }
    uint32_t bad = 0;
    for (uint32_t y = 0; w->way == BY_KEY && y < r->height; ++y) {
        const uint8_t *from = pixel_at(w, w->now, r->left, r->top + y);
        for (size_t x = 0; x < r->width; ++x) {
            uint32_t a;
            uint32_t b;
            memcpy(&a, from + x * PIXEL, PIXEL);
            memcpy(&b, key, PIXEL);
            bad |= (uint32_t)(from[x * PIXEL + 3U] != 255U) | (uint32_t)(a == b);
        }
    }
    return bad == 0U;
}

/*
 * Makes holes where nothing has changed. False when a new pixel lets others shine through, when it is not worth it, or
 * when there is no place for the colour that holes take by index.
 */
static bool make_holes(pagella_animation_writer *w, const pagella_rectangle *r) {
    enum { WORTH = 32 }; /* one pixel in so many */
    static const uint8_t none[PIXEL];
    const uint8_t *hole = (w->way == BY_KEY) ? key : none;
    size_t same = 0;
    uint8_t clear = 255;
    for (uint32_t y = 0; y < r->height; ++y) {
        const uint8_t *a = pixel_at(w, w->now, r->left, r->top + y);
        const uint8_t *b = pixel_at(w, w->before, r->left, r->top + y);
        uint8_t *to = w->part + (size_t)y * r->width * PIXEL;
        for (size_t x = 0; x < (size_t)r->width * PIXEL; x += PIXEL) {
            const bool is_same = memcmp(a + x, b + x, PIXEL) == 0;
            memcpy(to + x, is_same ? hole : a + x, PIXEL);
            same += is_same ? 1U : 0U;
            clear &= is_same ? 255U : a[x + 3U];
        }
    }
    return clear == 255U && same != 0U && same >= (size_t)r->width * r->height / WORTH &&
           (w->way != BY_INDEX || pag_plan_take_spare(&w->plan, 0));
}

/* Codes a part of a picture. */
static pagella_status code_part(pagella_animation_writer *w, const pagella_rectangle *r, const uint8_t *pixels,
                                size_t stride, pag_buffer *to, uint32_t *chunks) {
    static const pag_kind kinds[] = {[BY_INDEX] = PAG_INDEXED, [BY_KEY] = PAG_RGB, [BY_ALPHA] = PAG_RGBA};
    pag_plan_use(&w->plan, r->width, kinds[w->way]);
    const pag_pieces pieces = {
        .plan = &w->plan,
        .height = r->height,
        .pixels = pixels,
        .stride = stride,
        .threads = w->threads,
        .is_thorough = w->is_read_often,
        .is_later_frame = w->frames != 0U,
        .number = w->number + 1U,
        .sink = {pag_buffer_add, to},
        .sink_failure = PAGELLA_NO_MEMORY,
    };
    return pag_pieces_write(&pieces, chunks);
}

static void store_pair(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8U);
    p[1] = (uint8_t)v;
}

/* Writes a part of a picture as the next frame, whole or, if it is the new one, with holes when that is smaller. */
static pagella_status add_part(pagella_animation_writer *w, const pagella_rectangle *r, uint8_t *picture) {
    const size_t stride = (size_t)w->animation.width * PIXEL;
    pag_buffer whole = {0};
    pag_buffer holed = {0};
    uint32_t chunks = 0;
    uint32_t holed_chunks = 0;
    const bool may_have_holes = w->frames != 0U && picture == w->now;
    if (may_have_holes && w->way == BY_INDEX) { /* early, since a file names the alpha of all colours in front, too */
        pag_plan_keep_spare(&w->plan, 0);
    }
    const uint32_t spare = w->plan.spare;
    const bool has_holes = may_have_holes && make_holes(w, r);
    pagella_status status = code_part(w, r, pixel_at(w, picture, r->left, r->top), stride, &whole, &chunks);
    if (status == PAGELLA_OK && has_holes) {
        status = code_part(w, r, w->part, (size_t)r->width * PIXEL, &holed, &holed_chunks);
    }
    const bool is_holed = has_holes && holed.size < whole.size;
    if (!is_holed && w->plan.spare != spare) {
        pag_plan_free_spare(&w->plan, spare);
    }
    const uint32_t numbered = (w->frames != 0U) ? (is_holed ? holed_chunks : chunks) : 0U;
    if (status == PAGELLA_OK && (uint64_t)w->number + numbered > PAG_CHUNK_MOST) {
        status = PAGELLA_TOO_LARGE;
    }
    if (status == PAGELLA_OK) {
        uint8_t control[CONTROL_SIZE] = {0};
        uint8_t *p = control + PAG_CHUNK_HEAD;
        pag_store_number(p, w->number);
        pag_store_number(p + 4, r->width);
        pag_store_number(p + 8, r->height);
        pag_store_number(p + 12, r->left);
        pag_store_number(p + 16, r->top);
        p[25] = is_holed ? 1 : 0;
        const pag_buffer *best = is_holed ? &holed : &whole;
        const size_t begin = w->body.size;
        (void)pag_end_chunk(control, "fcTL", CONTROL_SIZE - PAG_CHUNK_HEAD - PAG_CHUNK_END);
        if (pag_buffer_add(&w->body, control, sizeof control) && pag_buffer_add(&w->body, best->bytes, best->size)) {
            w->number += 1U + numbered;
            w->last = begin;
            w->frames += 1U;
            w->has_holes = w->has_holes || is_holed;
        } else {
            status = PAGELLA_NO_MEMORY;
        }
    }
    free(whole.bytes);
    free(holed.bytes);
    return status;
}

/* Says how long the last frame lasts. What is too long for one becomes more frames, of a pixel that stays as it is. */
static pagella_status end_frame(pagella_animation_writer *w) {
    static const pagella_rectangle dot = {.width = 1, .height = 1};
    for (;;) {
        uint32_t per_second = 1000;
        uint64_t each = 1; /* millisecond */
        while (per_second > 1U && w->milliseconds / each > MOST_TIME && w->milliseconds % (each * 10U) == 0U) {
            per_second /= 10U;
            each *= 10U;
        }
        if (w->milliseconds / each > MOST_TIME) { /* whole seconds, and the rest later */
            per_second = 1;
            each = 1000;
        }
        const uint64_t time = (w->milliseconds / each < MOST_TIME) ? w->milliseconds / each : MOST_TIME;
        uint8_t *control = w->body.bytes + w->last;
        store_pair(control + PAG_CHUNK_HEAD + 20, (uint32_t)time);
        store_pair(control + PAG_CHUNK_HEAD + 22, per_second);
        (void)pag_end_chunk(control, "fcTL", CONTROL_SIZE - PAG_CHUNK_HEAD - PAG_CHUNK_END);
        w->milliseconds -= time * each;
        if (w->milliseconds == 0U) {
            return PAGELLA_OK;
        }
        const pagella_status status = add_part(w, &dot, w->before);
        if (status != PAGELLA_OK) {
            return status;
        }
    }
}

/* Puts all frames so far into a file. */
static pagella_status make_file(pagella_animation_writer *w, pag_buffer *file) {
    const pagella_status status = end_frame(w);
    if (status != PAGELLA_OK) {
        return status;
    }
    static const pag_kind kinds[] = {[BY_INDEX] = PAG_INDEXED, [BY_KEY] = PAG_RGB, [BY_ALPHA] = PAG_RGBA};
    pag_plan_drop_spare(&w->plan);
    pag_plan_use(&w->plan, w->animation.width, kinds[w->way]);
    uint8_t control[PAG_CHUNK_HEAD + 8 + PAG_CHUNK_END];
    pag_store_number(control + PAG_CHUNK_HEAD, w->frames);
    pag_store_number(control + PAG_CHUNK_HEAD + 4, w->animation.loops);
    uint8_t clear[PAG_CHUNK_HEAD + 6 + PAG_CHUNK_END] = {0};
    for (uint32_t k = 0; k < 3U; ++k) {
        clear[PAG_CHUNK_HEAD + 2U * k + 1U] = key[k];
    }
    const bool has_key = w->way == BY_KEY && w->has_holes;
    const pagella_sink sink = {pag_buffer_add, file};
    const bool is_fine = pag_head_write(&w->plan, w->animation.height, &w->extras, file) &&
                         pag_buffer_add(file, control, pag_end_chunk(control, "acTL", 8)) &&
                         (!has_key || pag_buffer_add(file, clear, pag_end_chunk(clear, "tRNS", 6))) &&
                         pag_buffer_add(file, w->body.bytes, w->body.size) && pag_end_write(&sink);
    return is_fine ? PAGELLA_OK : PAGELLA_NO_MEMORY;
}

static pagella_status add_picture(pagella_animation_writer *w, uint32_t milliseconds);

/* Writes all frames again in a way that can say more. This happens at most twice. */
static pagella_status change_way(pagella_animation_writer *w, way to) {
    if (w->frames == 0U) {
        w->way = to;
        return PAGELLA_OK;
    }
    pag_buffer file = {0};
    pagella_player *player = NULL;
    pagella_animation_writer *other = make_writer(&w->animation, w->threads, w->is_read_often);
    pagella_status status = (other != NULL) ? make_file(w, &file) : PAGELLA_NO_MEMORY;
    if (status == PAGELLA_OK) {
        other->way = to;
        const pagella_options options = {.threads = w->threads};
        status = pagella_player_open(file.bytes, file.size, &options, PAGELLA_RGBA, &player);
    }
    const size_t row = (size_t)w->animation.width * PIXEL;
    const size_t size = row * w->animation.height;
    for (pagella_shown shown = {0}; status == PAGELLA_OK && !shown.is_end;) {
        memcpy(other->now, other->before, size);
        status = pagella_player_next(player, other->now, row, &shown);
        if (status == PAGELLA_OK && !shown.is_end) {
            status = add_picture(other, shown.milliseconds);
        }
    }
    pagella_player_close(player);
    free(file.bytes);
    if (status == PAGELLA_OK) {
        uint8_t *now = other->now; /* the new picture is still to be added */
        other->now = w->now;
        w->now = now;
        const pag_buffer extras = other->extras;
        other->extras = w->extras;
        w->extras = extras;
        const pagella_animation_writer old = *w;
        *w = *other;
        *other = old;
    }
    pagella_animation_writer_close(other);
    return status;
}

/* Adds the picture that is there now. */
static pagella_status add_picture(pagella_animation_writer *w, uint32_t milliseconds) {
    pagella_rectangle r = {.width = w->animation.width, .height = w->animation.height};
    if (w->frames != 0U && !find_change(w, &r)) {
        w->milliseconds += milliseconds;
        return PAGELLA_OK;
    }
    pagella_status status = PAGELLA_OK;
    while (status == PAGELLA_OK && !can_say(w, &r)) {
        status = change_way(w, (w->way == BY_INDEX) ? BY_KEY : BY_ALPHA);
    }
    if (status == PAGELLA_OK && w->frames != 0U) {
        status = end_frame(w);
    }
    if (status == PAGELLA_OK) {
        status = add_part(w, &r, w->now);
    }
    w->milliseconds = milliseconds;
    uint8_t *before = w->before;
    w->before = w->now;
    w->now = before;
    return status;
}

pagella_status pagella_animation_writer_add(pagella_animation_writer *w, const pagella_picture *a,
                                            uint32_t milliseconds) {
    if (w == NULL || a == NULL || a->pixels == NULL || a->width != w->animation.width ||
        a->height != w->animation.height || (unsigned)a->layout >= PAG_LAYOUTS) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pag_shape shape = pag_shape_of(a->layout);
    const pag_shape wanted = pag_shape_of(PAGELLA_RGBA);
    if (shape.bits != 8U || a->stride / pag_shape_bytes(&shape) < a->width) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (w->status != PAGELLA_OK) {
        return w->status;
    }
    for (uint32_t y = 0; y < a->height; ++y) {
        pag_shape_convert(&shape, a->pixels + y * a->stride, a->width, &wanted, pixel_at(w, w->now, 0, y));
    }
    w->status = add_picture(w, milliseconds);
    return w->status;
}

pagella_status pagella_animation_writer_finish(pagella_animation_writer *w, uint8_t **file, size_t *size) {
    if (w == NULL || file == NULL || size == NULL || (w->status == PAGELLA_OK && w->frames == 0U)) {
        return PAGELLA_BAD_ARGUMENT;
    }
    if (w->status != PAGELLA_OK) {
        return w->status;
    }
    pag_buffer made = {0};
    const pagella_status status = make_file(w, &made);
    if (status == PAGELLA_OK) {
        pag_buffer_give(&made, file, size);
    } else {
        free(made.bytes);
    }
    w->status = PAGELLA_BAD_ARGUMENT; /* it is over */
    return status;
}
