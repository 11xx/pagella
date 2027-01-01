/* numbers: chunks of an animation are numbered with 31 bits, and a writer that runs out of numbers says so. The source
 * of the writer is part of this program, which could not write so many frames. */
#include "../src/animation_out.c"

#include "check.h"

int main(void) {
    uint8_t pixel[4] = {1, 2, 3, 255};
    const pagella_picture picture = {pixel, 4, 1, 1, PAGELLA_RGBA};
    pagella_animation_writer *w = NULL;
    CHECK(pagella_animation_writer_open(&(pagella_animation){1, 1, 0}, NULL, &w) == PAGELLA_OK);
    CHECK(pagella_animation_writer_add(w, &picture, 1) == PAGELLA_OK);
    w->number = PAG_CHUNK_MOST - 1;
    pixel[0] = 2;
    CHECK(pagella_animation_writer_add(w, &picture, 1) == PAGELLA_OK); /* with the last two numbers */
    for (uint32_t i = 0; i < 2U; ++i) {
        pixel[0] += 1U;
        CHECK(pagella_animation_writer_add(w, &picture, 1) == PAGELLA_TOO_LARGE);
    }
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(pagella_animation_writer_finish(w, &file, &size) == PAGELLA_TOO_LARGE && file == NULL);
    pagella_animation_writer_close(w);
    puts("no number is too large");
    return 0;
}
