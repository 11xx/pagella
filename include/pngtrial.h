#ifndef PNGTRIAL_H
#define PNGTRIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Writes PNG pictures of 8 bits a channel, and reads all still ones.
 *
 * Unless a comment says otherwise, pointers are not null and are used only during the call that they are passed to. A
 * function that fails leaves its results as they were, all but the pixels of a picture that it was reading. There is no
 * global state: any number of threads may use the library at once, each with its own arguments. Rows go from top to
 * bottom, each one stride bytes behind the one before. A stride is at least the bytes of the pixels in a row.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum pngtrial_status {
    PNGTRIAL_OK = 0,
    PNGTRIAL_NO_MEMORY,
    PNGTRIAL_BAD_ARGUMENT,
    PNGTRIAL_TOO_LARGE, /* more than the format or a limit of the caller allows */
    PNGTRIAL_NOT_PNG,
    PNGTRIAL_CUT_OFF, /* the file ends too early */
    PNGTRIAL_DAMAGED, /* the file breaks the rules of the format */
    PNGTRIAL_UNSUPPORTED, /* the file has 16 bits a channel, or needs what this library does not know */
} pngtrial_status;

/* A short English sentence. */
const char *pngtrial_status_text(pngtrial_status status);

/*
 * The samples of a pixel in the order in which they stand in memory. The byte X is ignored, or written as 255. The last
 * one is only for reading: its samples have 16 bits in the byte order of the machine, at any address.
 */
typedef enum pngtrial_layout {
    PNGTRIAL_RGB = 0,
    PNGTRIAL_RGBA,
    PNGTRIAL_RGBX,
    PNGTRIAL_BGRA,
    PNGTRIAL_BGRX,
    PNGTRIAL_BGR,
    PNGTRIAL_RGBA16,
} pngtrial_layout;

typedef struct pngtrial_picture {
    const uint8_t *pixels;
    size_t stride;
    uint32_t width;
    uint32_t height;
    pngtrial_layout layout;
} pngtrial_picture;

/* Null takes the usual ones, which are those of a structure full of zeros. */
typedef struct pngtrial_options {
    uint32_t threads; /* at most this many, with the calling one; 0 chooses. The file does not depend on it. */
    /* Most bytes that reading may take beside file and pixels. 0 stands for 256 MiB and 16 bytes for each pixel. */
    size_t memory;
} pngtrial_options;

/* Writes a complete file to memory that pngtrial_free releases. Colours are kept where alpha is 0. */
pngtrial_status pngtrial_write(const pngtrial_picture *picture, const pngtrial_options *options, uint8_t **file,
                               size_t *size);

typedef struct pngtrial_info {
    uint32_t width;
    uint32_t height;
    uint32_t bits; /* of a sample, or of an index into a table of colours: 1, 2, 4, 8 or 16 */
    bool has_alpha; /* or a colour that stands for nothing */
    bool has_colours; /* the file says what its colours mean, with a profile or numbers; if not, they are sRGB */
} pngtrial_info;

/* Looks at the chunks before the pixels, so that the first part of a file may do. */
pngtrial_status pngtrial_read_info(const uint8_t *file, size_t size, pngtrial_info *info);

/*
 * Reads a picture into the caller's memory, with the size that pngtrial_read_info gives. Grey and indexed pictures
 * become red, green and blue. Alpha is left out of layouts without it. A file of 16 bits needs the layout that has as
 * many. The pixels are exact, or undefined when reading fails.
 */
pngtrial_status pngtrial_read(const uint8_t *file, size_t size, const pngtrial_options *options, pngtrial_layout layout,
                              uint8_t *pixels, size_t stride);

/* The same into new memory that pngtrial_free releases, whose rows follow without gaps. info may be null. */
pngtrial_status pngtrial_read_new(const uint8_t *file, size_t size, const pngtrial_options *options,
                                  pngtrial_layout layout, uint8_t **pixels, pngtrial_info *info);

/* Releases memory that this library returned; null is allowed. */
void pngtrial_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
