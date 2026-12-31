#ifndef PAG_PLAY_H
#define PAG_PLAY_H

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pagella.h"

/* Plays a file as far as it goes. All that a frame changes has to be in the rectangle that it names. */
static inline void check_playing(const uint8_t *file, size_t size, const pagella_options *options) {
    enum { MOST = 30 };
    pagella_info info;
    CHECK(pagella_read_info(file, size, &info) == PAGELLA_OK);
    const pagella_layout layout = info.bits == 16U ? PAGELLA_BGRA16 : PAGELLA_BGR;
    const size_t each = info.bits == 16U ? 8U : 3U;
    const size_t stride = (size_t)info.width * each;
    uint8_t *pixels = malloc(stride * info.height);
    uint8_t *before = malloc(stride * info.height);
    CHECK(pixels != NULL && before != NULL);
    memset(pixels, 7, stride * info.height);
    pagella_player *player = NULL;
    pagella_status status = pagella_player_open(file, size, options, layout, &player);
    CHECK((status == PAGELLA_OK) == (player != NULL));
    uint64_t end = 0;
    pagella_shown shown = {0};
    for (uint32_t n = 0; status == PAGELLA_OK && n < MOST; ++n) {
        memcpy(before, pixels, stride * info.height);
        status = pagella_player_next(player, pixels, stride, &shown);
        if (status != PAGELLA_OK) {
            CHECK(pagella_player_next(player, pixels, stride, &shown) == status);
            break;
        }
        CHECK(shown.start == end);
        end += shown.milliseconds;
        if (shown.is_end) {
            CHECK(n == info.frames);
            break;
        }
        const pagella_rectangle r = shown.changed;
        CHECK(r.width != 0U && r.height != 0U && r.width <= info.width - r.left && r.height <= info.height - r.top);
        CHECK(n != 0U || (r.width == info.width && r.height == info.height));
        for (uint32_t y = 0; y < info.height; ++y) {
            const uint8_t *a = pixels + y * stride;
            const uint8_t *b = before + y * stride;
            const bool is_in = y >= r.top && y - r.top < r.height;
            const size_t left = is_in ? r.left * each : stride;
            const size_t right = is_in ? (r.left + (size_t)r.width) * each : stride;
            CHECK(memcmp(a, b, left) == 0 && memcmp(a + right, b + right, stride - right) == 0);
        }
    }
    pagella_player_close(player);
    free(before);
    free(pixels);
}

#endif
