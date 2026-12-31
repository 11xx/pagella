/* rivals ROUNDS FOLDER LIST [CODEC,...]: writes and reads the pictures of a list with every codec on one thread, from
 * memory to memory, and prints the columns of titellus's benchmark. The plug-ins are in FOLDER. */
#include <dlfcn.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <png.h>

#include "bench.h"
#include "check.h"

typedef struct runner {
    const char *name, *library, *symbol;
    int level;
} runner;

static const runner runners[] = {
    {"pagella", "pagella", "bench_pagella", 0},
    {"libpng-6", "png", "bench_libpng", 6},
    {"libpng-9", "png", "bench_libpng", 9},
    {"libpng-6-zlib", NULL, NULL, 6},
    {"libpng-9-zlib", NULL, NULL, 9},
    {"image-png-1", "rust", "bench_image_png", 1},
    {"image-png-2", "rust", "bench_image_png", 2},
    {"image-png-3", "rust", "bench_image_png", 3},
    {"fpnge-4", "fpnge", "bench_fpnge", 4},
    {"zenpng-0", "rust", "bench_zenpng", 0},
    {"zenpng-2", "rust", "bench_zenpng", 2},
    {"tabella", "tabella", "bench_tabella", 0},
    {"webp-z0", "webp", "bench_webp", 0},
    {"webp-z3", "webp", "bench_webp", 3},
    {"webp-z6", "webp", "bench_webp", 6},
    {"webp-z9", "webp", "bench_webp", 9},
    {"zenwebp-m0", "rust", "bench_zenwebp", 750},
    {"titellus", "titellus", "bench_titellus", 0},
};

enum {
    RUNNERS = sizeof runners / sizeof *runners,
    MOST_ROUNDS = 64,
    MOST_REPEATS = 32,
    SMALL = 1 << 18, /* bytes of pixels, below which one call is too short to be timed alone */
    SLOW = 400, /* milliseconds, above which one round is steady enough */
};

typedef enum measure {
    WRITE,
    WRITE_CPU,
    READ,
    READ_CPU,
    MEASURES,
} measure;

typedef struct result {
    double times[MEASURES];
    size_t size;
    bench_status status;
} result;

static double now(clockid_t clock) {
    struct timespec t;
    clock_gettime(clock, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int by_size(const void *a, const void *b) {
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return (x > y) - (x < y);
}

typedef struct stream {
    bench_bytes *bytes;
    size_t room, read;
} stream;

static void add_bytes(png_structp png, png_bytep data, size_t size) {
    stream *s = png_get_io_ptr(png);
    if (s->room - s->bytes->size < size) {
        s->room = (s->room + size) * 2U;
        s->bytes->data = realloc(s->bytes->data, s->room);
        CHECK(s->bytes->data != NULL);
    }
    memcpy(s->bytes->data + s->bytes->size, data, size);
    s->bytes->size += size;
}

static void give_bytes(png_structp png, png_bytep data, size_t size) {
    stream *s = png_get_io_ptr(png);
    CHECK(s->bytes->size - s->read >= size);
    memcpy(data, s->bytes->data + s->read, size);
    s->read += size;
}

static void flush_nothing(png_structp png) {
    (void)png;
}

/* The libpng of the system with the zlib of the system, which is what most programs use. */
static bench_status system_write(const bench_task *task, bench_bytes *out) {
    const bench_picture *p = task->picture;
    stream s = {.bytes = out};
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    png_set_write_fn(png, &s, add_bytes, flush_nothing);
    png_set_compression_level(png, task->level);
    png_set_IHDR(png, info, p->width, p->height, 8, p->channels == 4U ? PNG_COLOR_TYPE_RGB_ALPHA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (uint32_t y = 0; y < p->height; ++y) {
        png_write_row(png, p->pixels + (size_t)y * p->width * p->channels);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    return BENCH_OK;
}

static bench_status system_read(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    const bench_picture *p = task->picture;
    bench_bytes from = *file;
    stream s = {.bytes = &from};
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    png_set_read_fn(png, &s, give_bytes);
    png_read_info(png, info);
    *out = (bench_decoded){.width = p->width, .height = p->height, .channels = p->channels};
    out->pixels.data = malloc(p->size);
    CHECK(out->pixels.data != NULL);
    for (uint32_t y = 0; y < p->height; ++y) {
        png_read_row(png, out->pixels.data + (size_t)y * p->width * p->channels, NULL);
    }
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);
    return BENCH_OK;
}

static const char *system_version(void) {
    return PNG_LIBPNG_VER_STRING "+zlib";
}

static const bench_codec system_libpng = {.version = system_version, .write = system_write, .read = system_read};

static void release(bench_bytes *bytes) {
    if (bytes->release != NULL) {
        bytes->release(bytes);
    } else {
        free(bytes->data);
    }
}

/* What a reader gives may lack an alpha that is 255 everywhere, or be grey. */
static bool same(const bench_picture *p, const bench_decoded *back) {
    if (back->width != p->width || back->height != p->height) {
        return false;
    }
    for (size_t i = 0; i < (size_t)p->width * p->height; ++i) {
        const uint8_t *a = p->pixels + i * p->channels;
        const uint8_t *b = back->pixels.data + i * back->channels;
        const bool grey = back->channels < 3U;
        const bool clear = back->channels == 2U || back->channels == 4U;
        const uint8_t alpha = clear ? b[back->channels - 1U] : 255U;
        if (a[0] != b[0] || a[1] != b[grey ? 0 : 1] || a[2] != b[grey ? 0 : 2] ||
            (p->channels == 4U ? a[3] : 255U) != alpha) {
            return false;
        }
    }
    return true;
}

/* A small picture is done many times in the process, and the middle of the times counts. */
static result call(const runner *who, const bench_codec *codec, const bench_picture *p) {
    const bench_task task = {.picture = p, .directory = "/nowhere", .level = who->level, .threads = 1};
    double times[MEASURES][MOST_REPEATS];
    result r = {.status = BENCH_OK};
    const int repeats = p->size < SMALL ? MOST_REPEATS : 1;
    int done = 0;
    for (const double start = now(CLOCK_MONOTONIC); done < repeats; ++done) {
        if (done > 2 && now(CLOCK_MONOTONIC) - start > SLOW / 8) {
            break;
        }
        bench_bytes file = {0};
        bench_decoded out = {0};
        double cpu = now(CLOCK_PROCESS_CPUTIME_ID);
        double t = now(CLOCK_MONOTONIC);
        r.status = codec->write(&task, &file);
        times[WRITE][done] = now(CLOCK_MONOTONIC) - t;
        times[WRITE_CPU][done] = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
        if (r.status != BENCH_OK) {
            return r;
        }
        cpu = now(CLOCK_PROCESS_CPUTIME_ID);
        t = now(CLOCK_MONOTONIC);
        r.status = codec->read(&task, &file, &out);
        times[READ][done] = now(CLOCK_MONOTONIC) - t;
        times[READ_CPU][done] = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
        if (r.status == BENCH_OK && done == 0 && !same(p, &out)) {
            r.status = BENCH_FAILED;
        }
        if (r.status != BENCH_OK) {
            return r;
        }
        r.size = file.size;
        release(&file);
        release(&out.pixels);
    }
    for (int m = 0; m < MEASURES; ++m) {
        qsort(times[m], (size_t)done, sizeof(double), by_size);
        r.times[m] = times[m][done / 2];
    }
    return r;
}

static result in_new_process(const runner *who, const bench_codec *codec, const bench_picture *p) {
    int ends[2];
    result r = {.status = BENCH_FAILED};
    CHECK(pipe(ends) == 0);
    if (fork() == 0) {
        const result one = call(who, codec, p);
        _exit(write(ends[1], &one, sizeof one) != (ssize_t)sizeof one);
    }
    (void)close(ends[1]);
    if (read(ends[0], &r, sizeof r) != (ssize_t)sizeof r) {
        r = (result){.status = BENCH_FAILED};
    }
    (void)close(ends[0]);
    (void)wait(NULL);
    return r;
}

static const bench_codec *load(const char *folder, const runner *who) {
    if (who->library == NULL) {
        return &system_libpng;
    }
    char path[4096];
    (void)snprintf(path, sizeof path, "%s/libbench_%s.so", folder, who->library);
    void *library = dlopen(path, RTLD_LAZY | RTLD_GLOBAL | RTLD_DEEPBIND);
    if (library == NULL) {
        (void)fprintf(stderr, "%s\n", dlerror());
        return NULL;
    }
    const bench_codec *codec = dlsym(library, who->symbol);
    CHECK(codec != NULL);
    return codec;
}

static bench_picture open_picture(const char *path) {
    FILE *f = fopen(path, "rb");
    uint32_t head[4];
    CHECK(f != NULL && fread(head, 4, 4, f) == 4);
    bench_picture p = {.width = head[1], .height = head[2], .channels = head[3]};
    p.size = (size_t)p.width * p.height * p.channels;
    p.pixels = malloc(p.size);
    CHECK(p.pixels != NULL && fread(p.pixels, 1, p.size, f) == p.size && fclose(f) == 0);
    return p;
}

static uint64_t hash_of(const bench_picture *p) {
    uint64_t h = 0xcbf29ce484222325U;
    for (size_t i = 0; i < p->size; ++i) {
        h = (h ^ p->pixels[i]) * 0x100000001b3U;
    }
    return h;
}

static void race(const char *path, const char *kind, int rounds, const bench_codec *const *codecs) {
    static double times[RUNNERS][MEASURES][MOST_ROUNDS];
    bench_picture p = open_picture(path);
    result last[RUNNERS] = {{{0}, 0, BENCH_OK}};
    int turns[RUNNERS] = {0};
    for (int r = 0; r < rounds; ++r) {
        for (size_t who = 0; who < RUNNERS; ++who) {
            if (codecs[who] == NULL || (r > 0 && (last[who].times[WRITE] > SLOW || last[who].status != BENCH_OK))) {
                continue;
            }
            last[who] = in_new_process(&runners[who], codecs[who], &p);
            for (int m = 0; m < MEASURES; ++m) {
                times[who][m][turns[who]] = last[who].times[m];
            }
            ++turns[who];
        }
    }
    double load = 0;
    (void)getloadavg(&load, 1);
    for (size_t who = 0; who < RUNNERS; ++who) {
        if (codecs[who] == NULL) {
            continue;
        }
        static const char *const words[] = {"ok", "failed", "unsupported"};
        printf("%s\t%s\t%u\t%u\t%u\t%016" PRIx64, strrchr(path, '/') + 1, kind, p.width, p.height, p.channels,
               hash_of(&p));
        printf("\t%s\t%s\t%u\t1\t1\t1\t%s\t%s\t%d\t0\t%zu", runners[who].name, codecs[who]->version(),
               codecs[who]->revision, codecs[who]->reader != NULL ? codecs[who]->reader() : "own",
               words[last[who].status], turns[who], last[who].size);
        for (int m = 0; m < MEASURES; ++m) {
            double *t = times[who][m];
            const int n = turns[who];
            qsort(t, (size_t)n, sizeof(double), by_size);
            printf("\t%.6f\t%.6f\t%.6f", t[n / 2], t[n / 4], t[n * 3 / 4]);
        }
        printf("\t%.2f\n", load);
    }
    (void)fflush(stdout);
    free(p.pixels);
}

/* Whether a name is one of those between commas. */
static bool wanted(const char *names, const char *name) {
    const size_t length = strlen(name);
    for (const char *at = names; (at = strstr(at, name)) != NULL; at += length) {
        if ((at == names || at[-1] == ',') && (at[length] == ',' || at[length] == '\0')) {
            return true;
        }
    }
    return false;
}

int main(int argc, char **argv) {
    CHECK(argc == 4 || argc == 5);
    const int rounds = atoi(argv[1]);
    CHECK(rounds > 0 && rounds <= MOST_ROUNDS);
    const bench_codec *codecs[RUNNERS] = {NULL};
    (void)load(argv[2], &(runner){.library = "jxl", .symbol = "bench_read_jxl"}); /* which the plug-in rust wants */
    for (size_t i = 0; i < RUNNERS; ++i) {
        codecs[i] = argc == 4 || wanted(argv[4], runners[i].name) ? load(argv[2], &runners[i]) : NULL;
    }
    printf(
        "picture\tclass\twidth\theight\tchannels\thash\tcodec\tversion\trevision\tthreads\twrite_threads\tread_threads"
        "\treader\tstatus\trounds\tkept\tbytes");
    static const char *const names[MEASURES] = {"write", "write_cpu", "read", "read_cpu"};
    for (int m = 0; m < MEASURES; ++m) {
        printf("\t%s\t%s_q1\t%s_q3", names[m], names[m], names[m]);
    }
    printf("\tload\n");
    (void)fflush(stdout);
    FILE *list = fopen(argv[3], "r");
    CHECK(list != NULL);
    char path[4096];
    char kind[64];
    while (fscanf(list, "%4095[^\t]\t%63s\n", path, kind) == 2) {
        race(path, kind, rounds, codecs);
    }
    return fclose(list);
}
