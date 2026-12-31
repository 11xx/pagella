#ifndef PAGELLA_H
#define PAGELLA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Writes and reads PNG pictures of up to 16 bits a channel.
 *
 * Unless a comment says otherwise, pointers are not null and are used only during the call that they are passed to. A
 * context can be anything, and goes to the function beside it. A function that fails leaves its results as they were,
 * all but the pixels of a picture that it was reading. There is no global state: any number of threads may use the
 * library at once, each with its own arguments. Rows go from top to bottom, each one stride bytes behind the one before.
 * A stride is at least the bytes of the pixels in a row.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum pagella_status {
    PAGELLA_OK = 0,
    PAGELLA_NO_MEMORY,
    PAGELLA_BAD_ARGUMENT,
    PAGELLA_TOO_LARGE, /* more than the format or a limit of the caller allows */
    PAGELLA_SOURCE_FAILED, /* a function that gives rows returned false */
    PAGELLA_SINK_FAILED, /* a function that takes bytes or rows returned false */
    PAGELLA_NOT_PNG,
    PAGELLA_CUT_OFF, /* the file ends too early */
    PAGELLA_DAMAGED, /* the file breaks the rules of the format */
    PAGELLA_UNSUPPORTED, /* the layout cannot hold the file, or this library does not know what it needs */
} pagella_status;

/* A short English sentence. */
const char *pagella_status_text(pagella_status status);

/*
 * The samples of a pixel in the order in which they stand in memory. The byte X is ignored, or written as 255. Samples
 * have 8 bits, or 16 where the name ends so: these are in the byte order of the machine, at any address.
 */
typedef enum pagella_layout {
    PAGELLA_RGB = 0,
    PAGELLA_RGBA,
    PAGELLA_RGBX,
    PAGELLA_BGRA,
    PAGELLA_BGRX,
    PAGELLA_BGR,
    PAGELLA_GREY,
    PAGELLA_GREY_ALPHA,
    PAGELLA_RGB16,
    PAGELLA_RGBA16,
    PAGELLA_BGRA16,
    PAGELLA_GREY16,
    PAGELLA_GREY_ALPHA16,
} pagella_layout;

typedef struct pagella_picture {
    const uint8_t *pixels;
    size_t stride;
    uint32_t width;
    uint32_t height;
    pagella_layout layout;
} pagella_picture;

/* How the chunk sRGB says that the colours are sRGB, and what matters most where a device cannot show them all. */
typedef enum pagella_srgb {
    PAGELLA_NOT_SAID = 0,
    PAGELLA_SRGB_PERCEPTUAL,
    PAGELLA_SRGB_RELATIVE,
    PAGELLA_SRGB_SATURATION,
    PAGELLA_SRGB_ABSOLUTE,
} pagella_srgb;

/*
 * What a file says beside its pixels. Zeros say nothing. The library passes all this on to the byte and never acts on
 * it. If several members say what the colours mean, only the first of these counts: primaries with transfer, icc, srgb,
 * and gamma with chromaticities. Without any of them the colours are sRGB.
 */
typedef struct pagella_extras {
    const uint8_t *icc; /* an ICC profile: for grey with a layout of grey, and for RGB with others */
    size_t icc_size;
    const uint8_t *exif; /* begins with the byte order, "II" or "MM" */
    size_t exif_size;
    const uint8_t *xmp; /* text in UTF-8 */
    size_t xmp_size;
    /* What follows is only in PNG. First the numbers of ITU-T H.273: 12 and 13 are Display P3, 9 and 16 BT.2020 PQ. */
    uint8_t primaries;
    uint8_t transfer;
    bool is_narrow; /* black and white are not 0 and the largest sample, as in films */
    pagella_srgb srgb;
    uint32_t gamma; /* times 100,000: 45455 for 1 / 2.2 */
    uint32_t chromaticities[8]; /* x and y of white, red, green and blue, times 100,000 */
    uint32_t density_x; /* pixels for each metre, or only their ratio */
    uint32_t density_y;
    bool is_per_metre;
    /* The screen on which a picture was graded, for which primaries and transfer have to be there too. */
    uint16_t screen_chromaticities[8]; /* x and y of red, green, blue and white, times 50,000 */
    uint32_t screen_most; /* light in 1 / 10,000 cd/m2, as in what follows */
    uint32_t screen_least;
    uint32_t brightest_pixel;
    uint32_t brightest_average; /* of all pixels of a frame */
} pagella_extras;

/* Null takes the usual ones, which are those of a structure full of zeros. */
typedef struct pagella_options {
    uint32_t threads; /* at most this many, with the calling one; 0 chooses. The file does not depend on it. */
    /* Most bytes that reading may take beside file and pixels. 0 stands for 256 MiB and 16 bytes for each pixel. */
    size_t memory;
    const pagella_extras *extras; /* for writing, or null. What breaks the rules of PNG is a bad argument. */
} pagella_options;

/*
 * Writes a complete file to memory that pagella_free releases. Colours are kept where alpha is 0. What the pixels do not
 * need is left out of the file: an alpha that is full everywhere, colours where all is grey, and 8 of 16 bits.
 */
pagella_status pagella_write(const pagella_picture *picture, const pagella_options *options, uint8_t **file,
                             size_t *size);

/* Rows asked for once, from top to bottom, by one thread at a time but not always the same one. */
typedef struct pagella_rows {
    bool (*read)(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride);
    void *context;
    uint32_t width;
    uint32_t height;
    pagella_layout layout;
    /* Pixels in this layout that hold all colours of the picture, up to 256, or null when there may be more. */
    const uint8_t *colours;
    uint32_t colour_count;
} pagella_rows;

/* Takes a file in pieces, one behind the other. */
typedef struct pagella_sink {
    bool (*write)(void *context, const uint8_t *data, size_t size);
    void *context;
} pagella_sink;

/*
 * Writes rows that a function gives, to a sink, in the memory of about a megabyte for each thread, however long the
 * picture is. The sink is called by one thread at a time, but not always the same one. Up to 8 MiB of pixels are looked
 * at as a whole, and give the same file as pagella_write. Of more the library knows only what the layout says, so that
 * one of grey or without alpha makes the file smaller, and so do the colours. A pixel of another colour than those is a
 * bad argument. What the sink got is only of use when the call succeeds.
 */
pagella_status pagella_write_rows(const pagella_rows *rows, const pagella_options *options, const pagella_sink *sink);

typedef struct pagella_info {
    uint32_t width;
    uint32_t height;
    uint32_t bits; /* of a sample, or of an index into a table of colours: 1, 2, 4, 8 or 16 */
    bool has_alpha; /* or a colour that stands for nothing */
    bool is_grey; /* so that layouts of grey can hold it */
    bool has_colours; /* the file says that its colours are not sRGB: see pagella_read_extras */
} pagella_info;

/* Looks at the chunks before the pixels, so that the first part of a file may do. */
pagella_status pagella_read_info(const uint8_t *file, size_t size, pagella_info *info);

/*
 * Reads a picture into the caller's memory, with the size that pagella_read_info gives. Alpha is left out of layouts
 * without it. Grey and indexed pictures fit all layouts of colours, and fewer bits than 16 are spread over them. A file
 * of 16 bits in a layout of 8, or one with colours in a layout of grey, is PAGELLA_UNSUPPORTED. The pixels are exact, or
 * undefined when reading fails.
 */
pagella_status pagella_read(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                            uint8_t *pixels, size_t stride);

/* The same into new memory that pagella_free releases, whose rows follow without gaps. info may be null. */
pagella_status pagella_read_new(const uint8_t *file, size_t size, const pagella_options *options, pagella_layout layout,
                                uint8_t **pixels, pagella_info *info);

/* Takes rows from top to bottom, by one thread at a time but not always the same one. */
typedef struct pagella_rows_sink {
    bool (*write)(void *context, uint32_t first_row, uint32_t rows, const uint8_t *pixels, size_t stride);
    void *context;
} pagella_rows_sink;

/*
 * Gives a picture to a sink, some rows at a time. This takes some megabytes and, for a file that this library did not
 * write, as much as that has. Interlaced ones are held whole. What the sink got is only of use when the call succeeds.
 */
pagella_status pagella_read_rows(const uint8_t *file, size_t size, const pagella_options *options,
                                 pagella_layout layout, const pagella_rows_sink *sink);

/*
 * Gives what a file says beside its pixels, in one block of memory that pagella_free releases. Parts that are damaged or
 * break the rules are left out, and so is what a file that ends behind the start of its pixels has lost. All that this
 * gives can be written again.
 */
pagella_status pagella_read_extras(const uint8_t *file, size_t size, const pagella_options *options,
                                   pagella_extras **extras);

/* Releases memory that this library returned; null is allowed. */
void pagella_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
