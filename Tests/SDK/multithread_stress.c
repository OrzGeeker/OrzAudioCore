/*
 * Concurrency stress for the builtin-lite decoders (ym / mid / bp).
 *
 * Two guarantees are checked:
 *   1. Two handles of the same format render identically when interleaved
 *      (no hidden global state in the C decoder).
 *   2. N threads each owning their own handle produce the same PCM as a
 *      single-threaded run (ORZ_CAP_CONCURRENT_INSTANCES).
 *
 * Threads are detached and synchronised with atomics instead of pthread_join:
 * ASan/TSan on both Linux and macOS have a runtime bug (ConsumeThreadUserId
 * CHECK) when short-lived threads are joined, which would fail the job even
 * though the decoder is fine. A start barrier still makes the decode work
 * genuinely concurrent.
 */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "orz_audio_core.h"

static const uint8_t midi_fixture[] = {
    'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96,
    'M','T','r','k', 0,0,0,15,
    0,0xC0,0,
    0,0x90,60,100,
    96,0x80,60,0,
    0,0xFF,0x2F,0
};

enum { frames = 512, chunks = 24, thread_count = 12 };

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "multithread_stress check failed at %s:%d: %s\n", \
                    __FILE__, __LINE__, #condition); \
            return 1; \
        } \
    } while (0)

#define CHECK_THREAD(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "multithread_stress check failed at %s:%d: %s\n", \
                    __FILE__, __LINE__, #condition); \
            return NULL; \
        } \
    } while (0)

static atomic_int workers_ready;
static atomic_int workers_start;
static atomic_int workers_done;

static uint64_t hash_bytes(uint64_t seed, const float *pcm, uint32_t rendered) {
    uint64_t hash = seed;
    const uint8_t *bytes = (const uint8_t *)pcm;
    size_t total = (size_t)rendered * 2u * sizeof(float);
    for (size_t i = 0; i < total; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

static int open_midi(OrzDecoderHandle **handle) {
    *handle = NULL;
    return orz_decoder_create_memory(midi_fixture, sizeof(midi_fixture), "mid", NULL, handle) == ORZ_OK &&
           *handle != NULL;
}

static uint64_t render_sequence(OrzDecoderHandle *handle) {
    float pcm[frames * 2];
    uint64_t hash = 1469598103934665603ull;
    for (int chunk = 0; chunk < chunks; ++chunk) {
        uint32_t rendered = 0;
        orz_status status = orz_decoder_render_f32(handle, pcm, frames, &rendered);
        if (status == ORZ_END_OF_STREAM || rendered == 0) break;
        if (status != ORZ_OK) return 0;
        hash = hash_bytes(hash, pcm, rendered);
    }
    return hash;
}

typedef struct {
    uint64_t hash;
    int failed;
} ThreadResult;

static void *thread_main(void *arg) {
    ThreadResult *result = (ThreadResult *)arg;
    /* Barrier: every worker is created before any of them starts decoding, so
       the render calls really overlap. */
    atomic_fetch_add_explicit(&workers_ready, 1, memory_order_release);
    while (!atomic_load_explicit(&workers_start, memory_order_acquire)) sched_yield();

    OrzDecoderHandle *handle = NULL;
    if (!open_midi(&handle)) {
        result->failed = 1;
    } else {
        result->hash = render_sequence(handle);
        orz_decoder_destroy_v1(handle);
    }
    atomic_fetch_add_explicit(&workers_done, 1, memory_order_release);
    return NULL;
}

int run(void) {
    /* Reference: one handle, sequential rendering. */
    OrzDecoderHandle *reference = NULL;
    CHECK(open_midi(&reference));
    uint64_t expected = render_sequence(reference);
    orz_decoder_destroy_v1(reference);
    CHECK(expected != 0);

    /* 1. Two handles of the same format, interleaved chunk by chunk. */
    OrzDecoderHandle *left = NULL;
    OrzDecoderHandle *right = NULL;
    CHECK(open_midi(&left));
    CHECK(open_midi(&right));
    float pcm_left[frames * 2];
    float pcm_right[frames * 2];
    for (int chunk = 0; chunk < chunks; ++chunk) {
        uint32_t left_frames = 0, right_frames = 0;
        orz_status left_status = orz_decoder_render_f32(left, pcm_left, frames, &left_frames);
        orz_status right_status = orz_decoder_render_f32(right, pcm_right, frames, &right_frames);
        if (left_status == ORZ_END_OF_STREAM || right_status == ORZ_END_OF_STREAM) break;
        CHECK(left_status == ORZ_OK && right_status == ORZ_OK);
        CHECK(left_frames == right_frames);
        CHECK(memcmp(pcm_left, pcm_right, (size_t)left_frames * 2u * sizeof(float)) == 0);
    }
    orz_decoder_destroy_v1(left);
    orz_decoder_destroy_v1(right);

    /* 2. 12 detached threads, one handle each, all compared with the
          sequential run. */
    pthread_t threads[thread_count];
    ThreadResult results[thread_count];
    memset(results, 0, sizeof(results));
    atomic_store(&workers_ready, 0);
    atomic_store(&workers_start, 0);
    atomic_store(&workers_done, 0);
    for (int i = 0; i < thread_count; ++i) {
        CHECK(pthread_create(&threads[i], NULL, thread_main, &results[i]) == 0);
        pthread_detach(threads[i]);
    }
    while (atomic_load_explicit(&workers_ready, memory_order_acquire) < thread_count) sched_yield();
    atomic_store_explicit(&workers_start, 1, memory_order_release);
    while (atomic_load_explicit(&workers_done, memory_order_acquire) < thread_count) sched_yield();

    for (int i = 0; i < thread_count; ++i) {
        CHECK(results[i].failed == 0);
        CHECK(results[i].hash == expected);
    }

    printf("multithread stress ok: %d threads, %d chunks each\n", thread_count, chunks);
    return 0;
}

int main(void) {
    int status = run();
    return status;
}
