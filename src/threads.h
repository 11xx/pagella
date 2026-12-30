#ifndef PAG_THREADS_H
#define PAG_THREADS_H

#include <stdint.h>

/* How many threads to use for so many bytes in count pieces of work, when the caller asked for this many or for 0. */
uint32_t pag_threads_for(uint64_t bytes, uint32_t asked, uint32_t count);

#endif
