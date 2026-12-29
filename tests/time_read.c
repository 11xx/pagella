/* time_read rounds files: the least time to read each file, by this library and by libpng, and their average. THREADS
 * says how many this one may use. Pixels have 4 bytes, blue first. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <png.h>

#include "check.h"
#include "pngtrial.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    const int rounds = atoi(argv[1]);
    const pngtrial_options options = {.threads = getenv("THREADS") != NULL ? (uint32_t)atoi(getenv("THREADS")) : 1U};
    double sums[2] = {0};
    for (int a = 2; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        CHECK(f != NULL);
        static uint8_t file[1 << 27];
        const size_t size = fread(file, 1, sizeof file, f);
        (void)fclose(f);
        double least[2] = {1e9, 1e9};
        pngtrial_info info;
        CHECK(pngtrial_read_info(file, size, &info) == PNGTRIAL_OK);
        const size_t stride = (size_t)info.width * 4U;
        uint8_t *mine = malloc(stride * info.height);
        uint8_t *theirs = malloc(stride * info.height);
        CHECK(mine != NULL && theirs != NULL);
        for (int r = 0; r < rounds; ++r) {
            double t = now();
            CHECK(pngtrial_read(file, size, &options, PNGTRIAL_BGRA, mine, stride) == PNGTRIAL_OK);
            t = now() - t;
            least[0] = t < least[0] ? t : least[0];
            if (getenv("ALONE") != NULL) {
                continue;
            }
            t = now();
            png_image image = {.version = PNG_IMAGE_VERSION};
            CHECK(png_image_begin_read_from_memory(&image, file, size));
            image.format = PNG_FORMAT_BGRA;
            CHECK(png_image_finish_read(&image, NULL, theirs, (png_int_32)stride, NULL));
            t = now() - t;
            least[1] = t < least[1] ? t : least[1];
            CHECK(memcmp(mine, theirs, stride * info.height) == 0);
        }
        const char *name = strrchr(argv[a], '/') != NULL ? strrchr(argv[a], '/') + 1 : argv[a];
        if (getenv("SHORT") == NULL) {
            printf("%-34s %8zu %7.2f %7.2f\n", name, size, least[0], least[1]);
        }
        sums[0] += log(least[0]);
        sums[1] += log(least[1]);
        free(mine);
        free(theirs);
    }
    printf("average of %d: %.2f ms, libpng %.2f ms\n", argc - 2, exp(sums[0] / (argc - 2)), exp(sums[1] / (argc - 2)));
    return 0;
}
