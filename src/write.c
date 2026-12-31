#include "pagella.h"

#include <stdlib.h>

#include "extras.h"
#include "head_out.h"

enum {
    KEPT_BYTES = 8 << 20, /* a picture from a source that takes no more is looked at as a whole */
};

/* Writes a file whose plan is made. */
static pagella_status write_all(const pagella_options *options, pag_pieces *p) {
    const pagella_extras *extras = (options != NULL) ? options->extras : NULL;
    p->threads = (options != NULL) ? options->threads : 0U;
    pag_buffer chunks = {0};
    pag_buffer head = {0};
    pagella_status status = PAGELLA_NO_MEMORY;
    if (pag_extras_write(extras, &chunks) && pag_head_write(p->plan, p->height, &chunks, &head)) {
        status = p->sink.write(p->sink.context, head.bytes, head.size) ? PAGELLA_OK : p->sink_failure;
    }
    free(head.bytes);
    free(chunks.bytes);
    if (status == PAGELLA_OK) {
        status = pag_pieces_write(p, NULL);
    }
    if (status == PAGELLA_OK && !pag_end_write(&p->sink)) {
        status = p->sink_failure;
    }
    return status;
}

static pagella_status write_picture(const pagella_picture *a, const pagella_options *options, const pagella_sink *sink,
                                    pagella_status sink_failure) {
    pag_plan *plan = malloc(sizeof *plan);
    if (plan == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    pagella_status status = PAGELLA_NO_MEMORY;
    pag_plan_begin(plan, a->layout, a->width);
    if (pag_look_at_rows(plan, a->pixels, a->stride, a->height)) {
        pag_plan_end(plan, pag_profile_for((options != NULL) ? options->extras : NULL, a->layout));
        pag_pieces p = {
            .plan = plan,
            .height = a->height,
            .pixels = a->pixels,
            .stride = a->stride,
            .sink = *sink,
            .sink_failure = sink_failure,
        };
        status = write_all(options, &p);
    }
    free(plan);
    return status;
}

pagella_status pagella_write(const pagella_picture *picture, const pagella_options *options, uint8_t **file,
                             size_t *size) {
    if (picture == NULL || file == NULL || size == NULL || picture->pixels == NULL) {
        return PAGELLA_BAD_ARGUMENT;
    }
    pagella_status status =
        pag_check_write(picture->width, picture->height, picture->layout, (options != NULL) ? options->extras : NULL);
    if (status == PAGELLA_BAD_ARGUMENT) {
        return status;
    }
    const pag_shape shape = pag_shape_of(picture->layout);
    if (picture->stride / pag_shape_bytes(&shape) < picture->width) {
        return PAGELLA_BAD_ARGUMENT;
    }
    pag_buffer made = {0};
    if (status == PAGELLA_OK) {
        status = write_picture(picture, options, &(pagella_sink){pag_buffer_add, &made}, PAGELLA_NO_MEMORY);
    }
    if (status == PAGELLA_OK) {
        pag_buffer_give(&made, file, size);
    } else {
        free(made.bytes);
    }
    return status;
}

/* Reads a small picture whole, which then is written as if it had been in memory. */
static pagella_status write_kept(const pagella_rows *rows, size_t stride, const pagella_options *options,
                                 const pagella_sink *sink) {
    uint8_t *pixels = malloc(stride * rows->height);
    if (pixels == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    pagella_status status = PAGELLA_SOURCE_FAILED;
    if (rows->read(rows->context, 0, rows->height, pixels, stride)) {
        const pagella_picture picture = {
            .pixels = pixels,
            .stride = stride,
            .width = rows->width,
            .height = rows->height,
            .layout = rows->layout,
        };
        status = write_picture(&picture, options, sink, PAGELLA_SINK_FAILED);
    }
    free(pixels);
    return status;
}

pagella_status pagella_write_rows(const pagella_rows *rows, const pagella_options *options, const pagella_sink *sink) {
    if (rows == NULL || sink == NULL || rows->read == NULL || sink->write == NULL ||
        (rows->colours == NULL) != (rows->colour_count == 0U) || rows->colour_count > 256U) {
        return PAGELLA_BAD_ARGUMENT;
    }
    const pagella_extras *extras = (options != NULL) ? options->extras : NULL;
    pagella_status status = pag_check_write(rows->width, rows->height, rows->layout, extras);
    if (status != PAGELLA_OK) {
        return status;
    }
    const pag_shape shape = pag_shape_of(rows->layout);
    const size_t stride = (size_t)rows->width * pag_shape_bytes(&shape);
    if (rows->height <= KEPT_BYTES / stride) {
        return write_kept(rows, stride, options, sink);
    }
    pag_plan *plan = malloc(sizeof *plan);
    if (plan == NULL) {
        return PAGELLA_NO_MEMORY;
    }
    status = PAGELLA_NO_MEMORY;
    if (rows->colours != NULL) { /* they are a row of pixels themselves */
        pag_plan_begin(plan, rows->layout, rows->colour_count);
        status = pag_look_at_rows(plan, rows->colours, 0, 1) ? PAGELLA_OK : status;
        plan->width = rows->width;
        plan->is_told = true;
    } else {
        pag_plan_assume(plan, rows->layout, rows->width);
        status = PAGELLA_OK;
    }
    if (status == PAGELLA_OK) {
        pag_plan_end(plan, pag_profile_for(extras, rows->layout));
        pag_pieces p = {
            .plan = plan,
            .height = rows->height,
            .source = rows,
            .sink = *sink,
            .sink_failure = PAGELLA_SINK_FAILED,
        };
        status = write_all(options, &p);
    }
    free(plan);
    return status;
}
