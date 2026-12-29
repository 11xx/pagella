#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pngtrial.h"

/* For clang's libFuzzer: anything may be read, and whatever is read has to be the same in another layout. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    pngtrial_info info;
    if (pngtrial_read_info(data, size, &info) != PNGTRIAL_OK || (uint64_t)info.width * info.height > 1U << 18U) {
        return 0;
    }
    const pngtrial_options options = {.memory = (size_t)1U << 26U};
    uint8_t *a = NULL;
    uint8_t *b = NULL;
    const pngtrial_status first = pngtrial_read_new(data, size, &options, PNGTRIAL_RGBA, &a, NULL);
    const pngtrial_status second = pngtrial_read_new(data, size, &options, PNGTRIAL_BGR, &b, NULL);
    CHECK(first == second);
    for (size_t i = 0; first == PNGTRIAL_OK && i < (size_t)info.width * info.height; ++i) {
        CHECK(a[i * 4U] == b[i * 3U + 2U] && a[i * 4U + 1U] == b[i * 3U + 1U] && a[i * 4U + 2U] == b[i * 3U]);
    }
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
    const pngtrial_status third = pngtrial_read_new(other, size, &options, PNGTRIAL_RGBA, &c, NULL);
    CHECK(first == third);
    CHECK(first != PNGTRIAL_OK || memcmp(a, c, (size_t)info.width * info.height * 4U) == 0);
    pngtrial_free(c);
    free(other);
    pngtrial_free(a);
    pngtrial_free(b);
    return 0;
}
