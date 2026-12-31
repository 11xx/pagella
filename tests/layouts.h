#ifndef PAG_TEST_LAYOUTS_H
#define PAG_TEST_LAYOUTS_H

#include <string.h>

#include "pagella.h"

enum {
    LAYOUTS = PAGELLA_GREY_ALPHA16 + 1,
};

/* A letter for each sample: Y is grey. */
typedef struct look_of_layout {
    const char *order;
    uint32_t bits;
} look_of_layout;

static const look_of_layout looks[LAYOUTS] = {
    [PAGELLA_RGB] = {"RGB", 8},          [PAGELLA_RGBA] = {"RGBA", 8},     [PAGELLA_RGBX] = {"RGBX", 8},
    [PAGELLA_BGRA] = {"BGRA", 8},        [PAGELLA_BGRX] = {"BGRX", 8},     [PAGELLA_BGR] = {"BGR", 8},
    [PAGELLA_GREY] = {"Y", 8},           [PAGELLA_GREY_ALPHA] = {"YA", 8}, [PAGELLA_RGB16] = {"RGB", 16},
    [PAGELLA_RGBA16] = {"RGBA", 16},     [PAGELLA_BGRA16] = {"BGRA", 16},  [PAGELLA_GREY16] = {"Y", 16},
    [PAGELLA_GREY_ALPHA16] = {"YA", 16},
};

/* Whether the lower byte of a number comes first in memory. */
static inline int is_little(void) {
    return *(const uint8_t *)&(const uint16_t){1} == 1U;
}

static inline uint32_t samples_of(pagella_layout layout) {
    return (uint32_t)strlen(looks[layout].order);
}

static inline uint32_t bytes_of(pagella_layout layout) {
    return samples_of(layout) * looks[layout].bits / 8U;
}

static inline int is_grey_layout(pagella_layout layout) {
    return looks[layout].order[0] == 'Y';
}

/* What a layout has to hold for a pixel that is red, green, blue and alpha with so many bits. */
static inline int holds(pagella_layout layout, const uint8_t *pixel, const uint16_t rgba[4], uint32_t bits) {
    const look_of_layout *l = &looks[layout];
    for (uint32_t i = 0; l->order[i] != 0; ++i) {
        uint16_t v = pixel[i];
        if (l->bits == 16U) {
            memcpy(&v, pixel + (size_t)i * 2U, 2);
        }
        const char c = l->order[i];
        uint32_t wanted = c == 'R' || c == 'Y' ? rgba[0] : c == 'G' ? rgba[1] : c == 'B' ? rgba[2] : rgba[3];
        wanted = c == 'X' ? (1U << bits) - 1U : wanted;
        wanted *= bits < l->bits ? 257U : 1U;
        if (v != wanted) {
            return 0;
        }
    }
    return 1;
}

#endif
