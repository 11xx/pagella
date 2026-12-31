#include "threads.h"

#include <pthread.h>
#include <unistd.h>

#include "pool.h"

enum {
    THREAD_BYTES = 1 << 20, /* so many for each thread make it worth its start */
    USUAL_THREADS = 8,
};

static uint32_t count_cores(void) {
#ifdef _WIN32
    const long cores = pthread_num_processors_np();
#else
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return (cores < 1) ? 1U : (uint32_t)cores;
}

uint32_t pag_threads_for(uint64_t bytes, uint32_t asked, uint32_t count) {
    const uint32_t cores = count_cores();
    const uint32_t usual = (cores >= 2U * USUAL_THREADS) ? USUAL_THREADS : (cores + 1U) / 2U;
    uint64_t threads = (asked != 0U) ? asked : usual;
    const uint64_t worth = bytes / THREAD_BYTES + 1U;
    threads = (threads < worth) ? threads : worth;
    threads = (threads < count) ? threads : count;
    return (threads < PAG_MOST_THREADS) ? (uint32_t)threads : PAG_MOST_THREADS;
}
