#include "again.h"

#include <stdlib.h>
#include <string.h>

#include "carry.h"
#include "pagella.h"

enum {
    STRETCHED = 10, /* browsers show a frame of so many milliseconds, or fewer, for 100 */
};

static uint32_t bytes_of(pagella_layout layout) {
    switch (layout) {
    case PAGELLA_GREY:
        return 1;
    case PAGELLA_GREY_ALPHA:
    case PAGELLA_GREY16:
        return 2;
    case PAGELLA_RGB:
        return 3;
    case PAGELLA_RGB16:
        return 6;
    case PAGELLA_RGBA16:
        return 8;
    default: /* RGBA, and grey with alpha of 16 bits */
        return 4;
    }
}

/* The library finds out by itself what is grey. Only a profile for grey has to have a layout of grey. */
static pagella_layout layout_for(const pagella_info *info, bool is_grey) {
    static const pagella_layout layouts[2][2][2] = {
        {{PAGELLA_RGB, PAGELLA_RGBA}, {PAGELLA_RGB16, PAGELLA_RGBA16}},
        {{PAGELLA_GREY, PAGELLA_GREY_ALPHA}, {PAGELLA_GREY16, PAGELLA_GREY_ALPHA16}},
    };
    return layouts[is_grey ? 1 : 0][info->bits == 16U ? 1 : 0][info->has_alpha ? 1 : 0];
}

static pagella_status write_still(const buffer *old, const pagella_info *info, const pagella_options *options,
                                  buffer *made) {
    const bool is_grey = options->extras->icc_size != 0U && !has_kind_of_colours(old);
    const pagella_layout layout = layout_for(info, is_grey);
    uint8_t *pixels = NULL;
    pagella_status status = pagella_read_new(old->data, old->size, options, layout, &pixels, NULL);
    if (status == PAGELLA_OK) {
        const pagella_picture picture = {
            .pixels = pixels,
            .stride = (size_t)info->width * bytes_of(layout),
            .width = info->width,
            .height = info->height,
            .layout = layout,
        };
        status = pagella_write(&picture, options, &made->data, &made->size);
    }
    pagella_free(pixels);
    return status;
}

/* A file while it is played, with one full picture. */
typedef struct film {
    pagella_player *player;
    uint8_t *pixels;
    size_t stride, size;
    pagella_shown shown;
} film;

static void close_film(film *f) {
    pagella_player_close(f->player);
    free(f->pixels);
}

static pagella_status open_film(const buffer *file, const pagella_info *info, uint32_t threads, film *f) {
    const pagella_layout layout = (info->bits == 16U) ? PAGELLA_RGBA16 : PAGELLA_RGBA;
    *f = (film){.stride = (size_t)info->width * bytes_of(layout)};
    f->size = f->stride * info->height;
    f->pixels = calloc(info->height, f->stride);
    if (f->pixels == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    return pagella_player_open(file->data, file->size, &(pagella_options){.threads = threads}, layout, &f->player);
}

static uint64_t end_of(const film *f) {
    return f->shown.start + (f->shown.is_end ? 0U : f->shown.milliseconds);
}

/* A frame that is like the one before is joined with it, which players would notice if one of them was very short. */
static pagella_status write_moving(const buffer *old, const pagella_info *info, const pagella_options *options,
                                   buffer *made, bool *has_joined_short) {
    const pagella_animation animation = {.width = info->width, .height = info->height, .loops = info->loops};
    pagella_animation_writer *writer = NULL;
    film f;
    uint32_t frames = 0;
    bool has_short = false;
    pagella_status status = open_film(old, info, options->threads, &f);
    if (status == PAGELLA_OK) {
        status = pagella_animation_writer_open(&animation, options, &writer);
    }
    while (status == PAGELLA_OK) {
        status = pagella_player_next(f.player, f.pixels, f.stride, &f.shown);
        if (status != PAGELLA_OK || f.shown.is_end) {
            break;
        }
        const pagella_picture picture = {f.pixels, f.stride, info->width, info->height, PAGELLA_RGBA};
        status = pagella_animation_writer_add(writer, &picture, f.shown.milliseconds);
        has_short = has_short || f.shown.milliseconds <= STRETCHED;
        frames += 1U;
    }
    if (status == PAGELLA_OK) {
        status = pagella_animation_writer_finish(writer, &made->data, &made->size);
    }
    pagella_info now = {0};
    if (status == PAGELLA_OK) {
        status = pagella_read_info(made->data, made->size, &now);
    }
    *has_joined_short = has_short && now.frames < frames;
    pagella_animation_writer_close(writer);
    close_film(&f);
    return status;
}

const char *write_again(const buffer *old, uint32_t threads, bool is_read_often, buffer *made, bool *is_left_alone) {
    pagella_info info;
    pagella_status status = pagella_read_info(old->data, old->size, &info);
    if (status != PAGELLA_OK) {
        return pagella_status_text(status);
    }
    *is_left_alone = true;
    if (info.is_animation && info.bits == 16U) {
        return "is an animation of 16 bits a channel, and is left alone";
    }
    if (info.is_animation && has_still_apart(old)) {
        return "has a still picture beside its animation, and is left alone";
    }
    *is_left_alone = false;
    pagella_extras *said = NULL;
    status = pagella_read_extras(old->data, old->size, NULL, &said);
    if (status != PAGELLA_OK) {
        return pagella_status_text(status);
    }
    /* The profile decides whether the new file may be grey. All other things are carried over as they are. */
    const bool fits = !info.is_animation || has_kind_of_colours(old);
    const pagella_extras extras = {.icc = fits ? said->icc : NULL, .icc_size = fits ? said->icc_size : 0U};
    const pagella_options options = {.threads = threads, .extras = &extras, .is_read_often = is_read_often};
    bool has_joined_short = false;
    status = info.is_animation ? write_moving(old, &info, &options, made, &has_joined_short)
                               : write_still(old, &info, &options, made);
    pagella_free(said);
    if (has_joined_short) {
        *is_left_alone = true;
        return "has very short frames that would be joined, and is left alone";
    }
    return (status == PAGELLA_OK) ? NULL : pagella_status_text(status);
}

static bool next_frame(film *f) {
    return pagella_player_next(f->player, f->pixels, f->stride, &f->shown) == PAGELLA_OK;
}

static bool show_same(const film *a, const film *b) {
    return !b->shown.is_end && memcmp(a->pixels, b->pixels, a->size) == 0;
}

/* The new film may have joined frames that are alike, or have cut one that is long. */
static bool play_same(film *old, film *made) {
    bool is_first = true;
    for (; next_frame(old); is_first = false) {
        if (old->shown.is_end) {
            return next_frame(made) && made->shown.is_end && made->shown.start == old->shown.start;
        }
        const bool is_over = end_of(made) <= old->shown.start;
        if ((is_first || (is_over && (old->shown.milliseconds != 0U || !show_same(old, made)))) && !next_frame(made)) {
            return false;
        }
        while (show_same(old, made) && end_of(made) < end_of(old)) {
            if (!next_frame(made)) {
                return false;
            }
        }
        if (!show_same(old, made) || made->shown.start > end_of(old)) {
            return false;
        }
    }
    return false;
}

bool are_same(const buffer *old, const buffer *made, uint32_t threads) {
    pagella_info a;
    pagella_info b;
    if (pagella_read_info(old->data, old->size, &a) != PAGELLA_OK ||
        pagella_read_info(made->data, made->size, &b) != PAGELLA_OK || a.width != b.width || a.height != b.height ||
        a.has_colours != b.has_colours || a.is_animation != b.is_animation || (a.is_animation && a.loops != b.loops)) {
        return false;
    }
    film first = {0};
    film second = {0};
    const bool is_same = open_film(old, &a, threads, &first) == PAGELLA_OK &&
                         open_film(made, &a, threads, &second) == PAGELLA_OK && play_same(&first, &second);
    close_film(&second);
    close_film(&first);
    return is_same;
}
