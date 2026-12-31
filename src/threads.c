#include "threads.h"

#include <pthread.h>
#include <unistd.h>

#include "pool.h"

enum {
#if defined(PAG_SMALL_ZONES) || defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
    THREAD_BYTES = 1000, /* so that small files reach what needs several threads */
#else
    THREAD_BYTES = 1 << 20, /* so many for each thread make it worth its start */
#endif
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
    const uint64_t worth = bytes / THREAD_BYTES + 1U;
    uint64_t threads = (worth < count) ? worth : count;
    threads = (threads < PAG_MOST_THREADS) ? threads : PAG_MOST_THREADS;
    if (threads > 1U && asked == 0U) { /* only now, since the system reads a file to find out */
        const uint32_t cores = count_cores();
        asked = (cores >= 2U * USUAL_THREADS) ? USUAL_THREADS : (cores + 1U) / 2U;
    }
    return (asked == 0U || threads < asked) ? (uint32_t)threads : asked;
}
