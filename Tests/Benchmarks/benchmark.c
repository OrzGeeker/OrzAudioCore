/*
 * Decode benchmark probe.
 *
 * Emits one JSON object per fixture so script/benchmark.mjs can build a
 * cross-format/cross-platform trend report:
 *
 *   orz_benchmark --format mod --input fixture.mod --seconds 10
 *
 * Numbers are wall-clock on the host that runs it; only compare reports
 * produced on the same machine/OS. The goal is trend detection (a decoder
 * regression shows up as a realtime-factor or first-chunk drop), not an
 * absolute score.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#include "orz_audio_core.h"

static double now_ms(void) {
#if defined(_WIN32)
    /* MinGW does not provide timespec_get/TIME_UTC; QPC is monotonic. */
    LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

static uint8_t *read_file(const char *path, size_t *out_size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return NULL; }
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return NULL; }
    uint8_t *data = (uint8_t *)malloc((size_t)length);
    if (!data) { fclose(file); return NULL; }
    if (fread(data, 1, (size_t)length, file) != (size_t)length) { free(data); fclose(file); return NULL; }
    fclose(file);
    *out_size = (size_t)length;
    return data;
}

static void json_string(const char *value) {
    putchar('"');
    for (const char *cursor = value; cursor && *cursor; ++cursor) {
        unsigned char c = (unsigned char)*cursor;
        if (c == '"' || c == '\\') printf("\\%c", c);
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar((char)c);
    }
    putchar('"');
}

int main(int argc, char **argv) {
    const char *format = NULL, *input = NULL;
    double seconds = 10.0;
    uint32_t chunk = 2048;
    int seek = 1;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--format") && i + 1 < argc) format = argv[++i];
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--chunk") && i + 1 < argc) chunk = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--no-seek")) seek = 0;
        else { fprintf(stderr, "unknown argument: %s\n", argv[i]); return 2; }
    }
    if (!format || !input || seconds <= 0.0 || chunk == 0) {
        fprintf(stderr, "usage: orz_benchmark --format <id> --input <file> [--seconds N] [--chunk N] [--no-seek]\n");
        return 2;
    }

    size_t size = 0;
    uint8_t *data = read_file(input, &size);
    if (!data) { fprintf(stderr, "cannot read %s\n", input); return 2; }

    orz_decoder_config config;
    memset(&config, 0, sizeof(config));
    config.struct_size = (uint32_t)sizeof(config);
    config.abi_version = ORZ_ABI_VERSION;

    OrzDecoderHandle *decoder = NULL;
    double create_start = now_ms();
    orz_status status = orz_decoder_create_memory(data, size, format, &config, &decoder);
    double create_ms = now_ms() - create_start;
    if (status != ORZ_OK || !decoder) {
        printf("{\"format\": ");
        json_string(format);
        printf(", \"error\": {\"status\": %d, \"message\": ", (int)status);
        json_string(orz_status_message(status));
        printf("}}\n");
        free(data);
        return 1;
    }

    orz_stream_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    info.abi_version = ORZ_ABI_VERSION;
    orz_decoder_get_stream_info(decoder, &info);
    uint32_t channels = info.channels ? info.channels : 1;

    float *pcm = (float *)malloc((size_t)chunk * channels * sizeof(float));
    if (!pcm) { orz_decoder_destroy_v1(decoder); free(data); return 2; }

    double first_start = now_ms();
    uint32_t rendered = 0;
    status = orz_decoder_render_f32(decoder, pcm, chunk, &rendered);
    double first_chunk_ms = now_ms() - first_start;

    uint64_t target_frames = (uint64_t)(seconds * (double)info.sample_rate);
    uint64_t total_frames = rendered;
    double render_start = now_ms();
    while (total_frames < target_frames) {
        uint32_t want = chunk;
        uint64_t remaining = target_frames - total_frames;
        if (remaining < want) want = (uint32_t)remaining;
        uint32_t got = 0;
        status = orz_decoder_render_f32(decoder, pcm, want, &got);
        if (status == ORZ_END_OF_STREAM || got == 0) break;
        if (status != ORZ_OK) break;
        total_frames += got;
    }
    double render_ms = now_ms() - render_start;

    double seek_ms = -1.0;
    int seek_status = -100;
    int seek_fast_forward = 0;
    if (seek && info.duration_seconds > 0.0 && (info.capabilities & (ORZ_CAP_SEEK | ORZ_CAP_SEEK_FAST_FORWARD))) {
        uint64_t target = (uint64_t)(info.duration_seconds * 500.0);
        seek_fast_forward = (info.capabilities & ORZ_CAP_SEEK) == 0;
        double seek_start = now_ms();
        seek_status = (int)orz_decoder_seek(decoder, target);
        seek_ms = now_ms() - seek_start;
    }

    orz_decoder_stats stats;
    memset(&stats, 0, sizeof(stats));
    stats.struct_size = (uint32_t)sizeof(stats);
    stats.abi_version = ORZ_ABI_VERSION;
    int have_stats = orz_decoder_get_stats(decoder, &stats) == ORZ_OK;

    double audio_seconds = info.sample_rate > 0 ? (double)total_frames / (double)info.sample_rate : 0.0;
    double realtime_factor = render_ms > 0.0 ? audio_seconds / (render_ms / 1000.0) : 0.0;

    printf("{\"format\": ");
    json_string(format);
    printf(", \"inputBytes\": %zu", size);
    printf(", \"sampleRate\": %u, \"channels\": %u, \"durationSeconds\": %.6f",
           info.sample_rate, info.channels, info.duration_seconds);
    printf(", \"capabilities\": %u", info.capabilities);
    printf(", \"formatId\": ");
    json_string(info.format_id ? info.format_id : "");
    printf(", \"createMs\": %.3f, \"firstChunkMs\": %.3f", create_ms, first_chunk_ms);
    printf(", \"audioSeconds\": %.3f, \"renderMs\": %.3f, \"realtimeFactor\": %.3f",
           audio_seconds, render_ms, realtime_factor);
    printf(", \"earlyEos\": %s", total_frames < target_frames ? "true" : "false");
    if (seek_status == -100) {
        printf(", \"seek\": null");
    } else {
        printf(", \"seek\": {\"status\": %d, \"ms\": %.3f, \"fastForward\": %s}",
               seek_status, seek_ms, seek_fast_forward ? "true" : "false");
    }
    if (have_stats) {
        printf(", \"stats\": {\"renderCalls\": %llu, \"renderedFrames\": %llu, "
               "\"seekCalls\": %llu, \"fastForwardSeeks\": %llu}",
               (unsigned long long)stats.render_calls,
               (unsigned long long)stats.rendered_frames,
               (unsigned long long)stats.seek_calls,
               (unsigned long long)stats.seek_fast_forward_calls);
    }
    printf("}\n");

    free(pcm);
    orz_decoder_destroy_v1(decoder);
    free(data);
    return 0;
}
