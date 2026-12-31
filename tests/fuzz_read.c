#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pagella.h"
#include "play.h"
#include "rows_sink.h"
#include "same.h"

/* For clang's libFuzzer: anything may be read, and whatever is read has to be the same in another layout. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    pagella_info info;
    if (pagella_read_info(data, size, &info) != PAGELLA_OK || (uint64_t)info.width * info.height > 1U << 18U) {
        return 0;
    }
    const pagella_options options = {.memory = (size_t)1U << 26U};
    check_extras(data, size, &options);
    if (info.is_animation && (uint64_t)info.width * info.height <= 1U << 14U) {
        check_playing(data, size, &options);
    }
    uint8_t *a = NULL;
    uint8_t *b = NULL;
    const pagella_status first = pagella_read_new(data, size, &options, PAGELLA_RGBA, &a, NULL);
    const pagella_status second = pagella_read_new(data, size, &options, PAGELLA_BGR, &b, NULL);
    CHECK(first == second);
    for (size_t i = 0; first == PAGELLA_OK && i < (size_t)info.width * info.height; ++i) {
        CHECK(a[i * 4U] == b[i * 3U + 2U] && a[i * 4U + 1U] == b[i * 3U + 1U] && a[i * 4U + 2U] == b[i * 3U]);
    }
    check_rows(data, size, &options, PAGELLA_RGBA, first, a, (size_t)info.width * 4U);
    /* Layouts of 16 bits hold everything, and those of grey what is grey. */
    uint16_t *wide = NULL;
    uint8_t *bytes = NULL;
    const pagella_status third = pagella_read_new(data, size, &options, PAGELLA_RGBA16, &bytes, NULL);
    CHECK(third == first || (first == PAGELLA_UNSUPPORTED && info.bits == 16U));
    wide = (uint16_t *)(void *)bytes;
    for (size_t i = 0; first == PAGELLA_OK && i < (size_t)info.width * info.height * 4U; ++i) {
        CHECK(wide[i] == a[i] * 257U);
    }
    uint8_t *grey = NULL;
    const pagella_status fourth = pagella_read_new(data, size, &options, PAGELLA_GREY16, &grey, NULL);
    CHECK(fourth == (info.is_grey ? third : PAGELLA_UNSUPPORTED));
    for (size_t i = 0; fourth == PAGELLA_OK && i < (size_t)info.width * info.height; ++i) {
        CHECK(memcmp(grey + i * 2U, wide + i * 4U, 2) == 0 && wide[i * 4U] == wide[i * 4U + 1U]);
    }
    pagella_free(grey);
    pagella_free(bytes);
    /* A file that is read in pieces has to be the same without the chunk about them. */
    uint8_t *other = malloc(size);
    CHECK(other != NULL);
    memcpy(other, data, size);
    for (size_t at = 8; size - at >= 12U && memcmp(other + at + 4U, "IDAT", 4) != 0;) {
        if (memcmp(other + at + 4U, "piEC", 4) == 0) {
            other[at + 7U] = 'X';
        }
        const size_t length = (size_t)other[at] << 24U | (size_t)other[at + 1U] << 16U | (size_t)other[at + 2U] << 8U |
                              (size_t)other[at + 3U];
        at = (length < size - at - 12U) ? at + length + 12U : size;
    }
    uint8_t *c = NULL;
    const pagella_status fifth = pagella_read_new(other, size, &options, PAGELLA_RGBA, &c, NULL);
    CHECK(first == fifth);
    CHECK(first != PAGELLA_OK || memcmp(a, c, (size_t)info.width * info.height * 4U) == 0);
    pagella_free(c);
    free(other);
    pagella_free(a);
    pagella_free(b);
    return 0;
}
