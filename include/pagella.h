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
 * A stride is at least the bytes of the pixels in a row. Alpha is straight: no colour is multiplied with it.
 *
 * The library needs POSIX threads, and GCC or Clang to build it, whose vectors it uses on every processor.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum pagella_status {
    PAGELLA_OK = 0,
    PAGELLA_NO_MEMORY,
    PAGELLA_BAD_ARGUMENT,
    PAGELLA_TOO_LARGE, /* more than the format, a limit of memory or this library allows */
    PAGELLA_SOURCE_FAILED, /* a function that gives rows returned false */
    PAGELLA_SINK_FAILED, /* a function that takes bytes or rows returned false */
    PAGELLA_NOT_PNG,
    PAGELLA_CUT_OFF, /* the file ends too early */
    PAGELLA_DAMAGED, /* the file breaks the rules of the format where that may cost pixels */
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
    uint32_t width; /* up to 238,609,294, for all that is written */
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
 * and gamma with chromaticities. Without any of them the colours are sRGB. Beside srgb, gamma is 45455 or 0, and
 * chromaticities are those of sRGB or 0.
 *
 * Of a profile, Exif and XMP the library only looks at the head, and whether they are plainly cut short. Programs that
 * use what is in them have to check it. Each has at most 1 GiB.
 */
typedef struct pagella_extras {
    const uint8_t *icc; /* an ICC profile: for grey with a layout of grey, and for RGB with others */
    size_t icc_size;
    const uint8_t *exif; /* begins with the byte order, "II" or "MM" */
    size_t exif_size;
    const uint8_t *xmp; /* text in UTF-8, which nobody checks, without a zero */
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
    /*
     * Most bytes that reading may take beside file and pixels, also where it makes room for these itself, and beside
     * the stacks of its threads. 0 stands for 256 MiB and 16 bytes for each pixel. A file that needs more is
     * PAGELLA_TOO_LARGE.
     */
    size_t memory;
    const pagella_extras *extras; /* for writing, or null. What breaks the rules of PNG is a bad argument. */
    /* For files that are written once and read by many: smaller, for many times the time of writing. */
    bool is_read_often;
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
 * Writes rows that a function gives, to a sink, in memory that does not grow with the height: up to 8 MB for each
 * thread, or 16 MB with is_read_often, and more only where ten rows take that much. Extras are held beside that. The
 * sink is called by one thread at a time, but not always the same one, and maybe while another one asks for rows. Up to
 * 8 MiB of pixels are kept as well and looked at as a whole, and give the same file as pagella_write. Of more the
 * library knows only what the layout says, so that one of grey or without alpha makes the file smaller, and so do the
 * colours. A pixel of another colour than those is a bad argument, unless the file can hold it all the same: it is
 * never written as another one. What the sink got is only of use when the call succeeds.
 */
pagella_status pagella_write_rows(const pagella_rows *rows, const pagella_options *options, const pagella_sink *sink);

typedef struct pagella_info {
    uint32_t width;
    uint32_t height;
    uint32_t bits; /* of a sample, or of an index into a table of colours: 1, 2, 4, 8 or 16 */
    bool has_alpha; /* or a colour that stands for nothing */
    bool is_grey; /* so that layouts of grey can hold it. Its profile may still be for RGB, and need such a layout. */
    bool has_colours; /* the file says that its colours are not sRGB: see pagella_read_extras */
    bool is_animation; /* which a player shows; other functions read the picture for programs that know none */
    uint32_t frames; /* 1 for a still picture */
    uint32_t loops; /* how often players should show an animation, or 0 for no end */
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

typedef struct pagella_rectangle {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} pagella_rectangle;

/*
 * Reads only a rectangle inside a picture, as if that were all of it. Rows down to the last one of the rectangle are
 * unpacked on the way, so that it is there the sooner the higher up it stands. What stands further down is not looked
 * at, and so faults there may go unnoticed. This takes the memory of pagella_read_rows.
 */
pagella_status pagella_read_part(const uint8_t *file, size_t size, const pagella_options *options,
                                 pagella_layout layout, pagella_rectangle part, uint8_t *pixels, size_t stride);

/* Takes rows from top to bottom, by one thread at a time but not always the same one. */
typedef struct pagella_rows_sink {
    bool (*write)(void *context, uint32_t first_row, uint32_t rows, const uint8_t *pixels, size_t stride);
    void *context;
} pagella_rows_sink;

/*
 * Gives a picture to a sink, some rows at a time. This takes up to 9 MB for each thread, however long the picture is,
 * and more only where ten rows take that much. A file that this library did not write may need more, within the limit
 * of the options, and interlaced ones are held whole. What the sink got is only of use when the call succeeds.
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

typedef struct pagella_animation {
    uint32_t width;
    uint32_t height;
    uint32_t loops; /* how often players should show it, or 0 for no end */
} pagella_animation;

/* Writes one picture after another into a file. One thread at a time may use a writer. */
typedef struct pagella_animation_writer pagella_animation_writer;

/* The options say what they say for a still picture. A profile is for RGB. The writer copies what the extras hold. */
pagella_status pagella_animation_writer_open(const pagella_animation *animation, const pagella_options *options,
                                             pagella_animation_writer **writer);

/*
 * Adds a full picture of the size of the animation, in any layout of 8 bits, and how long to show it. The library finds
 * out what has changed. One that is like the one before lets that one last longer. A time may be 0, but browsers take
 * 100 in place of 10 and less. After any failure but a wrong argument, the writer can only be closed.
 */
pagella_status pagella_animation_writer_add(pagella_animation_writer *writer, const pagella_picture *picture,
                                            uint32_t milliseconds);

/* Gives the file, with at least one picture, in memory that pagella_free releases. Then the writer can be closed. */
pagella_status pagella_animation_writer_finish(pagella_animation_writer *writer, uint8_t **file, size_t *size);

/* Null is allowed. */
void pagella_animation_writer_close(pagella_animation_writer *writer);

/* A frame as it is played. */
typedef struct pagella_shown {
    bool is_end; /* there is none, and of the rest only start counts */
    uint64_t start; /* in milliseconds since the first frame */
    uint32_t milliseconds; /* may be 0. Browsers take 100 in place of 10 and less. */
    pagella_rectangle changed; /* holds all pixels that may differ from the frame before */
} pagella_shown;

/* Plays an animation from the first frame to the last. One thread at a time may use a player. */
typedef struct pagella_player pagella_player;

/*
 * A still picture plays as one frame. The file has to stay as it is until the player is closed. Frames are given in the
 * layout, and have the size that pagella_read_info gives. Where a frame lets others shine through, the samples are mixed
 * as they stand in the file, as browsers do, and not as light.
 */
pagella_status pagella_player_open(const uint8_t *file, size_t size, const pagella_options *options,
                                   pagella_layout layout, pagella_player **player);

/*
 * Reads the next frame, as a full picture. Only pixels in the changed rectangle are written, which is all of the first
 * frame, so that the memory has to hold the frame before. After any failure but a bad argument there are no more frames.
 */
pagella_status pagella_player_next(pagella_player *player, uint8_t *pixels, size_t stride, pagella_shown *shown);

/* Null is allowed. */
void pagella_player_close(pagella_player *player);

/* Releases memory that this library returned; null is allowed. */
void pagella_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
