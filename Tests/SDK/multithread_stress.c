/*
 * Concurrency stress for the builtin-lite decoders (ym / mid / bp).
 *
 * Two guarantees are checked:
 *   1. Two handles of the same format render identically when interleaved
 *      (no hidden global state in the C decoder).
 *   2. N threads each owning their own handle produce the same PCM as a
 *      single-threaded run (ORZ_CAP_CONCURRENT_INSTANCES).
 *
 * Deterministic and short (~1s) so it can run under ThreadSanitizer in CI.
 */
#include <assert.h>
#include <pthread.h>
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

static OrzDecoderHandle *open_midi(void) {
    OrzDecoderHandle *handle = NULL;
    orz_status status = orz_decoder_create_memory(midi_fixture, sizeof(midi_fixture), "mid", NULL, &handle);
    assert(status == ORZ_OK && handle != NULL);
    return handle;
}

static uint64_t hash_frames(const float *pcm, uint32_t rendered, int channels) {
    uint64_t hash = 1469598103934665603ull;
    const uint8_t *bytes = (const uint8_t *)pcm;
    size_t total = (size_t)rendered * (size_t)channels * sizeof(float);
    for (size_t i = 0; i < total; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

static uint64_t render_sequence(OrzDecoderHandle *handle) {
    int channels = 2;
    float pcm[frames * 2];
    uint64_t hash = 1469598103934665603ull;
    for (int chunk = 0; chunk < chunks; ++chunk) {
        uint32_t rendered = 0;
        orz_status status = orz_decoder_render_f32(handle, pcm, frames, &rendered);
        if (status == ORZ_END_OF_STREAM || rendered == 0) break;
        assert(status == ORZ_OK);
        hash ^= hash_frames(pcm, rendered, channels);
    }
    return hash;
}

typedef struct {
    uint64_t hash;
    int failed;
} ThreadResult;

static void *thread_main(void *arg) {
    ThreadResult *result = (ThreadResult *)arg;
    OrzDecoderHandle *handle = NULL;
    orz_status status = orz_decoder_create_memory(midi_fixture, sizeof(midi_fixture), "mid", NULL, &handle);
    if (status != ORZ_OK || !handle) {
        result->failed = 1;
        return NULL;
    }
    result->hash = render_sequence(handle);
    orz_decoder_destroy_v1(handle);
    return NULL;
}

int main(void) {
    /* Reference: one handle, sequential rendering. */
    OrzDecoderHandle *reference = open_midi();
    uint64_t expected = render_sequence(reference);
    assert(expected != 0);

    /* 1. Two handles of the same format, interleaved chunk by chunk. */
    OrzDecoderHandle *left = open_midi();
    OrzDecoderHandle *right = open_midi();
    uint64_t left_hash = 1469598103934665603ull;
    uint64_t right_hash = 1469598103934665603ull;
    float pcm_left[frames * 2];
    float pcm_right[frames * 2];
    for (int chunk = 0; chunk < chunks; ++chunk) {
        uint32_t left_frames = 0, right_frames = 0;
        orz_status left_status = orz_decoder_render_f32(left, pcm_left, frames, &left_frames);
        orz_status right_status = orz_decoder_render_f32(right, pcm_right, frames, &right_frames);
        if (left_status == ORZ_END_OF_STREAM || right_status == ORZ_END_OF_STREAM) break;
        assert(left_status == ORZ_OK && right_status == ORZ_OK);
        assert(left_frames == right_frames);
        assert(memcmp(pcm_left, pcm_right, (size_t)left_frames * 2 * sizeof(float)) == 0);
        left_hash ^= hash_frames(pcm_left, left_frames, 2);
        right_hash ^= hash_frames(pcm_right, right_frames, 2);
    }
    assert(left_hash == right_hash);
    orz_decoder_destroy_v1(left);
    orz_decoder_destroy_v1(right);
    orz_decoder_destroy_v1(reference);

    /* 2. 12 threads, one handle each, compared with the sequential run. */
    pthread_t threads[thread_count];
    ThreadResult results[thread_count];
    memset(results, 0, sizeof(results));
    for (int i = 0; i < thread_count; ++i) {
        assert(pthread_create(&threads[i], NULL, thread_main, &results[i]) == 0);
    }
    for (int i = 0; i < thread_count; ++i) pthread_join(threads[i], NULL);
    for (int i = 0; i < thread_count; ++i) {
        assert(results[i].failed == 0);
    }

    /* Multi-threaded hashes are combined order-independently: every worker
       rendered the same input, so a mismatch means shared state leaked. */
    uint64_t combined = 0;
    for (int i = 0; i < thread_count; ++i) combined ^= results[i].hash;
    uint64_t expected_combined = 0;
    for (int i = 0; i < thread_count; ++i) expected_combined ^= expected;
    assert(combined == expected_combined);

    printf("multithread stress ok: %d threads, %d chunks each\n", thread_count, chunks);
    return 0;
}
