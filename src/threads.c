#include "threads.h"

#include <unistd.h>

#include "pool.h"

enum {
    THREAD_BYTES = 1 << 20, /* so many for each thread make it worth its start */
    USUAL_THREADS = 8,
};

uint32_t pag_threads_for(uint64_t bytes, uint32_t asked, uint32_t count) {
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    const uint64_t usual = (cores >= 2L * USUAL_THREADS) ? USUAL_THREADS : ((uint64_t)cores + 1U) / 2U;
    uint64_t threads = (asked != 0U) ? asked : usual;
    const uint64_t worth = bytes / THREAD_BYTES + 1U;
    threads = (threads < worth) ? threads : worth;
    threads = (threads < count) ? threads : count;
    return (threads < PAG_MOST_THREADS) ? (uint32_t)threads : PAG_MOST_THREADS;
}
