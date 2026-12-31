#ifndef PAG_STEPS_H
#define PAG_STEPS_H

#include <stddef.h>
#include <stdint.h>

#include "deflate.h"

enum {
    PAG_LITERAL_SYMBOLS = 286,
    PAG_DISTANCE_SYMBOLS = 30,
    PAG_END_SYMBOL = 256,
    PAG_FIRST_LENGTH = 257,
    PAG_MOST_MATCH = 258,
};

/* Literals, then a copy; a length of 0 is for the literals that end a block. */
typedef struct pag_step {
    uint32_t literals;
    uint16_t length;
    uint16_t distance; /* less 1 */
} pag_step;

/* The steps of a block and how often they need each symbol. What the search remembers stands behind them. */
typedef struct pag_steps pag_steps;

pag_steps *pag_steps_new(size_t most);
void pag_steps_free(pag_steps *s);

/* Forgets everything before a new piece. */
void pag_steps_begin(pag_steps *s, const pag_lines *lines);

/* Finds the steps of the block that starts here, and gives its end. */
size_t pag_steps_find(pag_steps *s, size_t start);

typedef struct pag_block {
    const pag_step *steps;
    uint32_t count;
    uint32_t literal_freq[PAG_LITERAL_SYMBOLS];
    uint32_t distance_freq[PAG_DISTANCE_SYMBOLS];
} pag_block;

/* The block that was found last. */
const pag_block *pag_steps_block(const pag_steps *s);

/* How lengths and distances are written: a symbol, and more bits behind it. */
extern const uint16_t pag_length_base[PAG_LITERAL_SYMBOLS - PAG_FIRST_LENGTH];
extern const uint8_t pag_length_more[PAG_LITERAL_SYMBOLS - PAG_FIRST_LENGTH];
extern const uint16_t pag_distance_base[PAG_DISTANCE_SYMBOLS];

static inline uint32_t pag_distance_more(uint32_t symbol) {
    return (symbol < 4U) ? 0U : (symbol >> 1U) - 1U;
}

/* The symbol of a distance less 1: its highest bit, and the one behind that. */
static inline uint32_t pag_distance_symbol(uint32_t distance) {
    if (distance < 2U) {
        return distance;
    }
    const uint32_t top = 31U - (uint32_t)__builtin_clz(distance);
    return 2U * top + (distance >> (top - 1U) & 1U);
}

/* The symbol of a length less PAG_FIRST_LENGTH. */
static inline uint32_t pag_length_symbol(uint32_t length) {
    if (length < 11U || length == PAG_MOST_MATCH) {
        return (length < 11U) ? length - 3U : 28U;
    }
    const uint32_t top = 31U - (uint32_t)__builtin_clz(length - 3U);
    return 4U * top - 4U + ((length - 3U) >> (top - 2U) & 3U);
}

#endif
