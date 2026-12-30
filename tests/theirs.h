#ifndef PAG_THEIRS_H
#define PAG_THEIRS_H

#include <stdint.h>
#include <stdlib.h>

#include <png.h>

/* Reads a file with libpng, as red, green and blue, and alpha if there are 4 channels. Null when it does not. */
static inline uint8_t *read_theirs(const uint8_t *file, size_t size, uint32_t channels, uint32_t *w, uint32_t *h) {
    png_image image = {.version = PNG_IMAGE_VERSION};
    if (png_image_begin_read_from_memory(&image, file, size) == 0) {
        return NULL;
    }
    image.format = (channels == 4U) ? PNG_FORMAT_RGBA : PNG_FORMAT_RGB;
    uint8_t *p = malloc(PNG_IMAGE_SIZE(image));
    if (p == NULL || png_image_finish_read(&image, NULL, p, 0, NULL) == 0 || image.warning_or_error != 0U) {
        png_image_free(&image);
        free(p);
        return NULL;
    }
    *w = image.width;
    *h = image.height;
    return p;
}

#endif
