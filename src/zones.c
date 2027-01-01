#include "zones.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#include "cpu.h"
#include "feed.h"
#include "inflate.h"
#include "pool.h"
#include "sums.h"
#include "threads.h"
#include "unfilter.h"

#if PAG_X86
#include <immintrin.h>
#endif

enum {
#if defined(PAG_SMALL_ZONES) || defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION) /* small files come here in tests */
    LEAST_STREAM = 600,
    LEAST = 300,
    LEAST_ROOM = 3000,
    USUAL = 50000, /* the first one has to give a whole window */
    STEP = 5000,
    MOST_RATIO = 1000,
#else
    LEAST_STREAM = 1 << 20, /* bytes of a stream that is worth it at all */
    LEAST = 32 * 1024, /* bytes of the stream that are worth a zone */
    LEAST_ROOM = 1 << 20,
    USUAL = 1 << 20, /* bytes that a zone should give */
    STEP = 192 * 1024, /* bytes that are read at once when all before them is known */
    MOST_RATIO = 8, /* of all bytes to those of the stream. Beyond, too little of the time goes into the stream. */
#endif
    MOST_ROOM = 8 << 20, /* bytes that a zone may give before it waits for the one in front */
    LEAST_THREADS = 3, /* two take as long as one that reads in order */
    TIMES = 2, /* so much more than an average zone may give */
    MOST_LINE = 1 << 20,
    FOR_EACH = 4, /* zones for each thread, so that they share the work evenly */
    SEARCH = 128 * 1024, /* bytes in which a block should begin */
    MEANINGS = PAG_UNKNOWN + PAG_WINDOW,
    ALIGNED = 64,
};

typedef struct zone {
    uint64_t from; /* bit of the stream */
    uint64_t first; /* its first byte among those of all rows */
    uint64_t size;
    uint32_t adler;
    bool is_known; /* first, and the window, which is the bytes before it */
    bool is_placed; /* the rows before it are pixels. above is the last one, part is what there is of the next. */
    uint8_t *meaning; /* of all values that a zone can have: bytes stand for themselves, and the window follows them */
    uint8_t *above, *part;
} zone;

typedef struct zones {
    const pag_zones_task *task;
    size_t line;
    uint64_t bytes; /* of all rows */
    const uint8_t *data; /* the stream */
    size_t size;
    uint8_t *joined; /* the same, if it came in several chunks */
    size_t *chunks; /* for each one its place in the file, and in the stream */
    uint32_t chunk_count, joins;
    zone *all; /* and one more, for what comes out of the last */
    uint32_t count;
    uint8_t *memory; /* a share for each thread */
    size_t room; /* bytes that a zone may give before it waits for the one in front */
    size_t share, front; /* front is what stands before the bytes of a zone */
    uint32_t said; /* checksum behind the stream */
    _Atomic bool has_found, has_missed; /* a block, in any share of the stream */
    _Atomic bool has_failed;
    pthread_mutex_t lock; /* for is_known and is_placed */
    pthread_cond_t change;
} zones;

static void tell(zones *t, bool *what) {
    pthread_mutex_lock(&t->lock);
    *what = true;
    pthread_cond_broadcast(&t->change);
    pthread_mutex_unlock(&t->lock);
}

/* Zones are taken in order, so whatever is waited for is being worked at. */
static bool await(zones *t, const bool *what) {
    pthread_mutex_lock(&t->lock);
    while (!*what && !atomic_load(&t->has_failed)) {
        pthread_cond_wait(&t->change, &t->lock);
    }
    pthread_mutex_unlock(&t->lock);
    return !atomic_load(&t->has_failed);
}

/* Checks a share of the chunks, and puts them in a row. */
static void join_task(void *context, uint32_t worker, uint32_t index) {
    (void)worker;
    zones *t = context;
    const uint32_t end = (uint32_t)((uint64_t)t->chunk_count * (index + 1U) / t->joins);
    for (uint32_t i = (uint32_t)((uint64_t)t->chunk_count * index / t->joins); i < end; ++i) {
        const uint8_t *chunk = t->task->file + t->chunks[2U * i];
        const uint32_t length = pag_number(chunk);
        if (!pag_is_sound(chunk, length)) {
            atomic_store(&t->has_failed, true);
        }
        if (t->joined != NULL) {
            memcpy(t->joined + t->chunks[2U * i + 1U], chunk + PAG_CHUNK_HEAD, length);
        }
    }
}

/*
 * Looks for the first block in an even share of the stream. Where there are blocks, one is found long before another
 * search ends in vain. If that comes first, the stream is a single block, and the rest is not searched.
 */
static void find_task(void *context, uint32_t worker, uint32_t index) {
    zones *t = context;
    if (index == 0U || (atomic_load(&t->has_missed) && !atomic_load(&t->has_found))) {
        return;
    }
    pag_inflate *z = (pag_inflate *)(void *)(t->memory + worker * t->share);
    const uint64_t from = (uint64_t)t->size * index / t->count;
    const uint64_t next = (uint64_t)t->size * (index + 1U) / t->count;
    const uint64_t end = (next - from > SEARCH) ? from + SEARCH : next;
    const uint64_t found = pag_find_block(z, t->data, t->size, from * 8U, end * 8U);
    t->all[index].from = (found < end * 8U) ? found : 0U;
    atomic_store((found < end * 8U) ? &t->has_found : &t->has_missed, true);
}

#if PAG_X86
/* Whole steps of values that are all known. Returns how many values were done before the first step that is not. */
static PAG_AVX2 size_t pack_known(const uint16_t *from, uint8_t *to, size_t count) {
    const __m256i high = _mm256_set1_epi16((short)0xFF00);
    size_t i = 0;
    for (; i + 32U <= count; i += 32U) {
        const __m256i a = _mm256_loadu_si256((const __m256i *)(const void *)(from + i));
        const __m256i b = _mm256_loadu_si256((const __m256i *)(const void *)(from + i + 16U));
        if (_mm256_testz_si256(_mm256_or_si256(a, b), high) == 0) {
            break;
        }
        const __m256i packed = _mm256_permute4x64_epi64(_mm256_packus_epi16(a, b), _MM_SHUFFLE(3, 1, 2, 0));
        _mm256_storeu_si256((__m256i *)(void *)(to + i), packed);
    }
    return i;
}
#endif

/* Turns values into bytes, now that those before them are known. to may be the same memory. */
static void resolve(const uint16_t *from, uint8_t *to, size_t count, const uint8_t *meaning) {
    for (size_t i = 0; i < count;) {
#if PAG_X86
        if (pag_cpu_has_avx2()) {
            i += pack_known(from + i, to + i, count - i);
        }
#endif
        const size_t end = (count - i < 64U) ? count : i + 64U;
        for (; i + 4U <= end; i += 4U) {
            uint16_t v[4];
            memcpy(v, (const uint8_t *)from + i * 2U, 8);
            const uint8_t bytes[4] = {meaning[v[0]], meaning[v[1]], meaning[v[2]], meaning[v[3]]};
            memcpy(to + i, bytes, 4);
        }
        for (; i < end; ++i) {
            uint16_t v;
            memcpy(&v, (const uint8_t *)from + i * 2U, 2);
            to[i] = meaning[v];
        }
    }
}

/*
 * The first rows of a zone. What its first row lacks stands in the zones before. Rows from the first one on that does
 * not look up can be placed before that is known.
 */
static bool place_first(zones *t, uint32_t index, void *room, uint8_t *bytes, size_t count) {
    const pag_zones_task *task = t->task;
    zone *s = &t->all[index];
    uint8_t *last = t->all[index + 1U].above;
    const uint32_t y = (uint32_t)(s->first / t->line);
    const size_t before = (size_t)(s->first % t->line);
    uint8_t *rows = bytes - before;
    const uint32_t whole = (uint32_t)((before + count) / t->line);
    uint32_t free = (before != 0U) ? 1U : 0U;
    while (free < whole && rows[free * t->line] > PAG_SUB) {
        free += 1U;
    }
    free = (free < whole) ? free : whole;
    if ((free < whole &&
         !task->place(task->context, room, rows + free * t->line, whole - free, y + free, NULL, last)) ||
        !await(t, &s->is_placed)) {
        return false;
    }
    memcpy(rows, s->part, before);
    if (free != 0U) {
        /* Its last row matters only when no later one is there. */
        uint8_t *kept = (free == whole) ? last : s->part;
        return task->place(task->context, room, rows, free, y, (y != 0U) ? s->above : NULL, kept);
    }
    if (whole == 0U) {
        memcpy(last, s->above, t->line);
    }
    return true;
}

/* What the zone behind this one has to know. window is null if it is there already. */
static void tell_next(zones *t, uint32_t index, const uint8_t *window) {
    zone *next = &t->all[index + 1U];
    next->first = t->all[index].first + t->all[index].size;
    if (window != NULL) {
        memcpy(next->meaning + PAG_UNKNOWN, window, PAG_WINDOW);
    }
    tell(t, &next->is_known);
}

/* The first bytes of a zone, whose window is not known while they are read. */
static bool read_unknown(zones *t, uint32_t index, pag_inflate *z, uint8_t *bytes, size_t *count) {
    zone *s = &t->all[index];
    uint16_t *values = (uint16_t *)(void *)(bytes - (size_t)PAG_WINDOW * 2U);
    for (uint32_t i = 0; i < PAG_WINDOW; ++i) {
        values[i] = (uint16_t)(PAG_UNKNOWN + i);
    }
    size_t at = PAG_WINDOW;
    if (!pag_inflate_wide(z, values, &at, (size_t)PAG_WINDOW + t->room) || !await(t, &s->is_known)) {
        return false;
    }
    *count = at - PAG_WINDOW;
    s->size = *count;
    if (z->block == PAG_ENDED) {
        resolve(values + *count, t->all[index + 1U].meaning + PAG_UNKNOWN, PAG_WINDOW, s->meaning);
        tell_next(t, index, NULL);
    }
    resolve(values + PAG_WINDOW, bytes, *count, s->meaning);
    return true;
}

/* Goes on in order after the first bytes, of which those from used on are no whole row. */
static bool read_known(zones *t, uint32_t index, pag_inflate *z, void *room, uint8_t *memory, size_t at, size_t used) {
    const pag_zones_task *task = t->task;
    zone *s = &t->all[index];
    zone *next = &t->all[index + 1U];
    while (z->block != PAG_ENDED) {
        const size_t window = (at > PAG_WINDOW) ? at - PAG_WINDOW : 0U;
        const size_t from = (used < window) ? used : window;
        memmove(memory, memory + from, at - from);
        at -= from;
        used -= from;
        const size_t before = at;
        if (!pag_inflate_until(z, memory, &at, at + STEP)) {
            return false;
        }
        const uint64_t first = s->first + s->size - (before - used);
        s->adler = pag_adler(s->adler, memory + before, at - before);
        s->size += at - before;
        const uint32_t rows = (uint32_t)((at - used) / t->line);
        const uint32_t y = (uint32_t)(first / t->line);
        if (s->first + s->size > t->bytes ||
            (rows != 0U &&
             !task->place(task->context, room, memory + used, rows, y, (y != 0U) ? next->above : NULL, next->above))) {
            return false;
        }
        used += rows * t->line;
    }
    if (!next->is_known) { /* only this thread changes that */
        if (at < PAG_WINDOW) {
            return false;
        }
        tell_next(t, index, memory + at - PAG_WINDOW);
    }
    memcpy(next->part, memory + used, at - used);
    tell(t, &next->is_placed);
    return true;
}

static bool read_zone(zones *t, uint32_t index, uint8_t *share) {
    zone *s = &t->all[index];
    pag_inflate *z = (pag_inflate *)(void *)share;
    uint8_t *room = share + sizeof *z;
    uint8_t *memory = share + t->share - t->front - (t->room + PAG_BEHIND) * 2U;
    size_t at = 0;
    size_t used = 0;
    pag_inflate_at(z, t->data, t->size, s->from);
    z->stop = (index + 1U < t->count) ? t->all[index + 1U].from : 0U;
    s->adler = 1;
    if (index != 0U) {
        uint8_t *bytes = memory + t->front;
        size_t count = 0;
        if (!read_unknown(t, index, z, bytes, &count) || s->first + count > t->bytes ||
            !place_first(t, index, room, bytes, count)) {
            return false;
        }
        s->adler = pag_adler(1, bytes, count);
        const size_t before = (size_t)(s->first % t->line);
        at = t->front + count;
        used = t->front - before + (before + count) / t->line * t->line;
    }
    return read_known(t, index, z, room, memory, at, used) &&
           (index + 1U < t->count || pag_inflate_trailer(z, &t->said));
}

static void zone_task(void *context, uint32_t worker, uint32_t index) {
    zones *t = context;
    if (!atomic_load(&t->has_failed) && !read_zone(t, index, t->memory + worker * t->share)) {
        pthread_mutex_lock(&t->lock);
        atomic_store(&t->has_failed, true);
        pthread_cond_broadcast(&t->change);
        pthread_mutex_unlock(&t->lock);
    }
}

/* Goes through the chunks. With a list, it notes where they are. */
static bool list_chunks(zones *t, size_t *list) {
    const pag_zones_task *task = t->task;
    uint32_t length = 0;
    bool is_cut = false;
    t->chunk_count = 0;
    t->size = 0;
    for (size_t at = task->head->pixels; pag_pixels_at(task->file, task->size, at, &length, &is_cut) && !is_cut;) {
        if (list != NULL) {
            list[2U * t->chunk_count] = at;
            list[2U * t->chunk_count + 1U] = t->size;
        }
        t->chunk_count += 1U;
        t->size += length;
        at += (size_t)length + PAG_CHUNK_HEAD + PAG_CHUNK_END;
    }
    return !is_cut && t->chunk_count != 0U;
}

/* Whether the first block has codes of its own. Files of stored blocks, or of fixed codes, seldom have others. */
static bool begins_with_codes(const zones *t) {
    const uint8_t *chunk = t->task->file + t->task->head->pixels;
    return pag_number(chunk) > PAG_ZLIB_HEAD && (chunk[PAG_CHUNK_HEAD + PAG_ZLIB_HEAD] >> 1U & 3U) == 2U;
}

/* Everything is there: finds the zones and reads them. */
static bool read_all(zones *t, pag_pool *pool) {
    t->joins = pag_pool_threads(pool);
    pag_pool_run(pool, t->joins, join_task, t);
    if (atomic_load(&t->has_failed) || !pag_is_zlib_head(t->data)) {
        return false;
    }
    pag_pool_run(pool, t->count, find_task, t);
    t->all[0].from = (uint64_t)PAG_ZLIB_HEAD * 8U;
    uint32_t count = 0;
    for (uint32_t i = 0; i < t->count; ++i) { /* those without a block belong to the one before */
        t->all[count].from = t->all[i].from;
        count += (t->all[i].from != 0U) ? 1U : 0U;
    }
    t->count = count;
    if (count < 2U) {
        return false;
    }
    pag_pool_run(pool, t->count, zone_task, t);
    uint32_t adler = 1;
    for (uint32_t i = 0; i < t->count; ++i) {
        adler = pag_adler_join(adler, t->all[i].adler, t->all[i].size);
    }
    return !atomic_load(&t->has_failed) && t->all[t->count].first == t->bytes && pag_is_whole(adler, t->said);
}

bool pag_read_zones(const pag_zones_task *task, uint32_t threads) {
    const pag_head *h = task->head;
    zones t = {.task = task, .line = pag_row_bytes(h, h->width) + 1U};
    t.bytes = (uint64_t)t.line * h->height;
    if (h->is_interlaced || t.line > MOST_LINE || !list_chunks(&t, NULL) || t.size < LEAST_STREAM ||
        t.bytes / t.size > MOST_RATIO || !begins_with_codes(&t)) {
        return false;
    }
    const uint64_t by_size = t.size / LEAST;
    const uint64_t by_bytes = t.bytes / USUAL + 1U;
    uint64_t count = (by_size < by_bytes) ? by_size : by_bytes;
    threads = pag_threads_for(t.bytes, threads, (count < PAG_MOST_THREADS) ? (uint32_t)count : PAG_MOST_THREADS);
    count = (count < (uint64_t)threads * FOR_EACH) ? count : (uint64_t)threads * FOR_EACH;
    if (threads < LEAST_THREADS || count < 2U) {
        return false;
    }
    t.count = (uint32_t)count;
    /* More than a zone has on average, so that few have to wait, and enough for what reading in order needs. */
    const uint64_t room = t.bytes / count * TIMES;
    t.room = (room > MOST_ROOM) ? (size_t)MOST_ROOM : (room < LEAST_ROOM) ? (size_t)LEAST_ROOM : (size_t)room;
    t.front = (size_t)PAG_WINDOW * 2U + ((t.line + ALIGNED - 1U) & ~(size_t)(ALIGNED - 1));
    const uint64_t share = sizeof(pag_inflate) + task->room + t.front + ((uint64_t)t.room + PAG_BEHIND) * 2U + ALIGNED;
    const size_t side = MEANINGS + 2U * t.line;
    const uint64_t rest = (t.chunk_count > 1U ? t.size : 0U) + (uint64_t)t.chunk_count * 2U * sizeof *t.chunks +
                          (count + 1U) * (sizeof *t.all + side) + pag_pool_size();
    if (share * threads + rest > task->memory) {
        return false;
    }
    t.share = (size_t)share & ~(size_t)(ALIGNED - 1);
    t.memory = malloc(t.share * threads);
    t.joined = (t.chunk_count > 1U) ? malloc(t.size) : NULL;
    t.chunks = malloc((size_t)t.chunk_count * 2U * sizeof *t.chunks);
    t.all = calloc(t.count + 1U, sizeof *t.all);
    uint8_t *sides = malloc((t.count + 1U) * side);
    pag_pool *pool = NULL;
    if (t.memory != NULL && t.chunks != NULL && t.all != NULL && sides != NULL &&
        (t.joined != NULL || t.chunk_count == 1U)) {
        (void)list_chunks(&t, t.chunks);
        t.data = (t.joined != NULL) ? t.joined : task->file + h->pixels + PAG_CHUNK_HEAD;
        for (uint32_t i = 0; i <= t.count; ++i) {
            t.all[i].meaning = sides + i * side;
            for (uint32_t k = 0; k < 256U; ++k) {
                t.all[i].meaning[k] = (uint8_t)k;
            }
            t.all[i].above = t.all[i].meaning + MEANINGS;
            t.all[i].part = t.all[i].above + t.line;
        }
        pool = pag_pool_open(threads);
    }
    bool is_fine = false;
    if (pool != NULL) {
        pthread_mutex_init(&t.lock, NULL);
        pthread_cond_init(&t.change, NULL);
        is_fine = read_all(&t, pool);
        pag_pool_close(pool);
        pthread_cond_destroy(&t.change);
        pthread_mutex_destroy(&t.lock);
    }
    free(sides);
    free(t.all);
    free(t.chunks);
    free(t.joined);
    free(t.memory);
    return is_fine;
}
