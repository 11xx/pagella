/* pagella or, built with -DTABELLA, tabella as a plug-in like those that titellus's benchmark makes of the rivals. */
#include "bench.h"

#ifdef TABELLA
#include "tabella.h"
#define NAME(rest) tabella_##rest
#define VALUE(rest) TABELLA_##rest
#define CODEC bench_tabella
#else
#include "pagella.h"
#define NAME(rest) pagella_##rest
#define VALUE(rest) PAGELLA_##rest
#define CODEC bench_pagella
#endif

extern __attribute__((visibility("default"))) const bench_codec CODEC;

static const char *version(void) {
    return OWN_VERSION;
}

static void release(bench_bytes *bytes) {
    NAME(free)(bytes->data);
}

static bench_status write_file(const bench_task *task, bench_bytes *out) {
    const bench_picture *from = task->picture;
    const NAME(picture) picture = {
        .pixels = from->pixels,
        .stride = (size_t)from->width * from->channels,
        .width = from->width,
        .height = from->height,
        .layout = from->channels == 4U ? VALUE(RGBA) : VALUE(RGB),
    };
    const NAME(options) options = {.threads = task->threads};
    *out = (bench_bytes){.release = release};
    return NAME(write)(&picture, &options, &out->data, &out->size) == VALUE(OK) ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_file(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    const bench_picture *from = task->picture;
    const NAME(options) options = {.threads = task->threads};
    uint8_t *pixels = NULL;
    if (NAME(read_new)(file->data, file->size, &options, from->channels == 4U ? VALUE(RGBA) : VALUE(RGB), &pixels,
                       NULL) != VALUE(OK)) {
        return BENCH_FAILED;
    }
    *out = (bench_decoded){
        .pixels = {.data = pixels, .size = from->size, .release = release},
        .width = from->width,
        .height = from->height,
        .channels = from->channels,
    };
    return BENCH_OK;
}

const bench_codec CODEC = {.version = version, .revision = 1, .write = write_file, .read = read_file};
