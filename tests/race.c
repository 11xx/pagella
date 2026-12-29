/* race rounds folder pictures: this library, the libpng of the system and the plug-ins of titellus's benchmark, which
 * are in the folder, take turns. Each call has a new process, and both writing and reading go from memory to memory. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <png.h>

#include "bench.h"
#include "check.h"
#include "pngtrial.h"

typedef struct result {
    double write, read;
    size_t size;
    int same;
} result;

typedef struct runner {
    const char *name, *library, *symbol;
    int level;
    uint32_t threads;
} runner;

static const runner runners[] = {
    {"preview", NULL, NULL, 0, 1},
    {"preview@8", NULL, NULL, 0, 8},
    {"libpng-6-zlib", NULL, "libpng", 6, 1},
    {"libpng-6-ng", "png", "bench_libpng", 6, 1},
    {"libpng-1-ng", "png", "bench_libpng", 1, 1},
    {"fpnge-4", "fpnge", "bench_fpnge", 4, 1},
    {"image-png-2", "rust", "bench_image_png", 2, 1},
};

enum {
    RUNNERS = sizeof runners / sizeof *runners,
    MOST_ROUNDS = 64,
};

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

typedef struct bytes {
    uint8_t *at;
    size_t size, room, read;
} bytes;

static void add_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    if (b->room - b->size < size) {
        b->room = (b->room + size) * 2U;
        b->at = realloc(b->at, b->room);
        CHECK(b->at != NULL);
    }
    memcpy(b->at + b->size, data, size);
    b->size += size;
}

static void give_bytes(png_structp png, png_bytep data, size_t size) {
    bytes *b = png_get_io_ptr(png);
    CHECK(b->size - b->read >= size);
    memcpy(data, b->at + b->read, size);
    b->read += size;
}

static void flush_nothing(png_structp png) {
    (void)png;
}

static uint8_t *system_libpng(const bench_picture *p, int level, result *r) {
    bytes b = {0};
    double t = now();
    const size_t row = (size_t)p->width * p->channels;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    png_set_write_fn(png, &b, add_bytes, flush_nothing);
    png_set_compression_level(png, level);
    png_set_IHDR(png, info, p->width, p->height, 8, p->channels == 4U ? PNG_COLOR_TYPE_RGB_ALPHA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (uint32_t y = 0; y < p->height; ++y) {
        png_write_row(png, p->pixels + y * row);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    r->write = now() - t;
    r->size = b.size;
    t = now();
    png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    info = png_create_info_struct(png);
    png_set_read_fn(png, &b, give_bytes);
    png_read_info(png, info);
    uint8_t *back = malloc(row * p->height);
    CHECK(back != NULL);
    for (uint32_t y = 0; y < p->height; ++y) {
        png_read_row(png, back + y * row, NULL);
    }
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);
    r->read = now() - t;
    return back;
}

static result call(const runner *who, const bench_codec *codec, const bench_picture *p) {
    result r = {0};
    const uint8_t *back = NULL;
    if (codec != NULL) {
        const bench_task task = {.picture = p, .directory = "/nowhere", .level = who->level, .threads = who->threads};
        bench_bytes file = {0};
        bench_decoded out = {0};
        double t = now();
        CHECK(codec->write(&task, &file) == BENCH_OK);
        r.write = now() - t;
        r.size = file.size;
        t = now();
        CHECK(codec->read(&task, &file, &out) == BENCH_OK);
        r.read = now() - t;
        back = out.pixels.data;
    } else if (who->symbol != NULL) {
        back = system_libpng(p, who->level, &r);
    } else {
        const pngtrial_options options = {.threads = who->threads};
        const pngtrial_layout layout = p->channels == 4U ? PNGTRIAL_RGBA : PNGTRIAL_RGB;
        const pngtrial_picture picture = {p->pixels, (size_t)p->width * p->channels, p->width, p->height, layout};
        uint8_t *file = NULL;
        uint8_t *mine = NULL;
        double t = now();
        CHECK(pngtrial_write(&picture, &options, &file, &r.size) == PNGTRIAL_OK);
        r.write = now() - t;
        t = now();
        CHECK(pngtrial_read_new(file, r.size, &options, layout, &mine, NULL) == PNGTRIAL_OK);
        r.read = now() - t;
        back = mine;
    }
    r.same = memcmp(back, p->pixels, (size_t)p->width * p->height * p->channels) == 0;
    return r;
}

static int by_size(const void *a, const void *b) {
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return (x > y) - (x < y);
}

static const bench_codec *load(const char *folder, const runner *who) {
    if (who->library == NULL) {
        return NULL;
    }
    char path[4096];
    (void)snprintf(path, sizeof path, "%s/libbench_%s.so", folder, who->library);
    void *library = dlopen(path, RTLD_LAZY | RTLD_GLOBAL | RTLD_DEEPBIND);
    if (library == NULL) {
        (void)fprintf(stderr, "%s\n", dlerror());
        exit(1);
    }
    const bench_codec *codec = dlsym(library, who->symbol);
    CHECK(codec != NULL);
    return codec;
}

int main(int argc, char **argv) {
    const int rounds = atoi(argv[1]);
    CHECK(argc > 3 && rounds > 0 && rounds <= MOST_ROUNDS);
    const bench_codec *codecs[RUNNERS];
    (void)load(argv[2], &(runner){.library = "jxl", .symbol = "bench_read_jxl"}); /* which that of image-png wants */
    for (size_t i = 0; i < RUNNERS; ++i) {
        codecs[i] = load(argv[2], &runners[i]);
    }
    for (int a = 3; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        uint32_t head[4];
        CHECK(f != NULL && fread(head, 4, 4, f) == 4);
        bench_picture p = {.width = head[1], .height = head[2], .channels = head[3]};
        p.size = (size_t)p.width * p.height * p.channels;
        uint8_t *pixels = malloc(p.size);
        CHECK(pixels != NULL && fread(pixels, 1, p.size, f) == p.size && fclose(f) == 0);
        p.pixels = pixels;
        double times[RUNNERS][2][MOST_ROUNDS];
        result last[RUNNERS] = {{0}};
        int turns[RUNNERS] = {0};
        for (int r = 0; r < rounds; ++r) {
            for (size_t who = 0; who < RUNNERS; ++who) {
                if (r > 0 && last[who].write > 100.0) {
                    continue; /* slow ones are steady enough */
                }
                int ends[2];
                CHECK(pipe(ends) == 0);
                if (fork() == 0) {
                    const result one = call(&runners[who], codecs[who], &p);
                    _exit(write(ends[1], &one, sizeof one) != (ssize_t)sizeof one);
                }
                (void)close(ends[1]);
                if (read(ends[0], &last[who], sizeof last[who]) != (ssize_t)sizeof last[who]) {
                    int status = 0;
                    (void)wait(&status);
                    (void)fprintf(stderr, "%s failed with %d\n", runners[who].name, status);
                    return 1;
                }
                (void)close(ends[0]);
                (void)wait(NULL);
                times[who][0][turns[who]] = last[who].write;
                times[who][1][turns[who]++] = last[who].read;
            }
        }
        for (size_t who = 0; who < RUNNERS; ++who) {
            qsort(times[who][0], (size_t)turns[who], sizeof(double), by_size);
            qsort(times[who][1], (size_t)turns[who], sizeof(double), by_size);
            printf("%s\t%s\t%zu\t%.3f\t%.3f\t%d\n", strrchr(argv[a], '/') + 1, runners[who].name, last[who].size,
                   times[who][0][turns[who] / 2], times[who][1][turns[who] / 2], last[who].same);
        }
        (void)fflush(stdout);
        free(pixels);
    }
    return 0;
}
