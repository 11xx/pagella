#ifndef PAG_SAME_H
#define PAG_SAME_H

#include <string.h>

#include "check.h"
#include "pagella.h"

static inline int is_same_part(const uint8_t *a, size_t a_size, const uint8_t *b, size_t b_size) {
    return a_size == b_size && (a_size == 0U || memcmp(a, b, a_size) == 0) && (b_size != 0U || b == NULL);
}

static inline int is_same(const pagella_extras *a, const pagella_extras *b) {
    return is_same_part(a->icc, a->icc_size, b->icc, b->icc_size) &&
           is_same_part(a->exif, a->exif_size, b->exif, b->exif_size) &&
           is_same_part(a->xmp, a->xmp_size, b->xmp, b->xmp_size) && a->primaries == b->primaries &&
           a->transfer == b->transfer && a->is_narrow == b->is_narrow && a->srgb == b->srgb && a->gamma == b->gamma &&
           memcmp(a->chromaticities, b->chromaticities, sizeof a->chromaticities) == 0 &&
           a->density_x == b->density_x && a->density_y == b->density_y && a->is_per_metre == b->is_per_metre &&
           memcmp(a->screen_chromaticities, b->screen_chromaticities, sizeof a->screen_chromaticities) == 0 &&
           a->screen_most == b->screen_most && a->screen_least == b->screen_least &&
           a->brightest_pixel == b->brightest_pixel && a->brightest_average == b->brightest_average;
}

/* Whatever a file says can be written again, and is the same then. */
static inline void check_extras(const uint8_t *file, size_t size, const pagella_options *options) {
    static const uint8_t pixels[4];
    const pagella_picture picture = {.pixels = pixels, .stride = 4, .width = 1, .height = 1, .layout = PAGELLA_RGBA};
    pagella_extras *a = NULL;
    const pagella_status status = pagella_read_extras(file, size, options, &a);
    CHECK((status == PAGELLA_OK) == (a != NULL));
    if (a == NULL || (a->icc != NULL && memcmp(a->icc + 16, "GRAY", 4) == 0)) {
        pagella_free(a);
        return;
    }
    uint8_t *again = NULL;
    size_t again_size = 0;
    pagella_extras *b = NULL;
    CHECK(pagella_write(&picture, &(pagella_options){.extras = a}, &again, &again_size) == PAGELLA_OK);
    CHECK(pagella_read_extras(again, again_size, NULL, &b) == PAGELLA_OK && is_same(a, b));
    pagella_free(b);
    pagella_free(again);
    pagella_free(a);
}

#endif
