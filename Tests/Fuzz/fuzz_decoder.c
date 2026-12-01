/*
 * libFuzzer entry point for the public decoder API.
 *
 * Covers the whole untrusted-input path: probe → create → stream info →
 * render → seek → subsong → stats → destroy, with bounded work so a single
 * input cannot hang the fuzzer.
 *
 * Build (clang only):
 *   cmake --preset fuzz && cmake --build .cmake-build/fuzz --target orz_fuzz_decoder
 * Run:
 *   ./script/fuzz.sh            # 60s, seeded by Tests/Fuzz/corpus
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "orz_audio_core.h"

/* When set, the input is opened with this hint instead of probing; that keeps a
   finding attributable to one decoder and avoids feeding arbitrary bytes to
   parsers that cannot take it. */
static const char *forced_format = NULL;

enum {
    /* No supported module needs more; keeps the fuzzer honest about limits. */
    max_input_bytes = 256 * 1024,
    max_render_chunks = 32,
    chunk_frames = 256,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 32 || size > max_input_bytes) return 0;

    /* Probe first: exercises format detection without trusting the extension. */
    orz_probe_result probe;
    memset(&probe, 0, sizeof(probe));
    probe.struct_size = (uint32_t)sizeof(probe);
    probe.abi_version = ORZ_ABI_VERSION;
    int have_probe = 0;
    if (forced_format) {
        have_probe = 1;
        probe.format_id = forced_format;
    } else {
        have_probe = orz_probe(data, size, NULL, &probe) == ORZ_OK && probe.format_id;
    }

    orz_decoder_config config;
    memset(&config, 0, sizeof(config));
    config.struct_size = (uint32_t)sizeof(config);
    config.abi_version = ORZ_ABI_VERSION;
    config.subsong = have_probe ? (uint32_t)(data[0] % 2u) : 0u;

    OrzDecoderHandle *handle = NULL;
    /* Half the runs pass a hint (possibly wrong), half let the SDK detect. */
    const char *hint = forced_format ? forced_format : (have_probe && (data[1] & 1u) ? probe.format_id : NULL);
    if (orz_decoder_create_memory(data, size, hint, &config, &handle) != ORZ_OK || !handle) {
        return 0;
    }

    orz_stream_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    info.abi_version = ORZ_ABI_VERSION;
    if (orz_decoder_get_stream_info(handle, &info) != ORZ_OK || info.channels == 0 || info.channels > 8) {
        orz_decoder_destroy_v1(handle);
        return 0;
    }

    float pcm[chunk_frames * 8];
    uint32_t rendered = 0;
    for (int chunk = 0; chunk < max_render_chunks; ++chunk) {
        orz_status status = orz_decoder_render_f32(handle, pcm, chunk_frames, &rendered);
        if (status == ORZ_END_OF_STREAM) break;
        if (status != ORZ_OK || rendered == 0) break;
        if (data[2] == (uint8_t)chunk) {
            /* Occasionally cancel mid-stream: the next render must report it. */
            orz_decoder_cancel(handle);
            orz_decoder_render_f32(handle, pcm, chunk_frames, &rendered);
            break;
        }
    }

    if (info.subsong_count > 1) {
        orz_subsong_info subsong;
        memset(&subsong, 0, sizeof(subsong));
        subsong.struct_size = (uint32_t)sizeof(subsong);
        subsong.abi_version = ORZ_ABI_VERSION;
        orz_get_subsong_info(handle, (uint32_t)(data[3] % info.subsong_count), &subsong);
        orz_decoder_select_subsong_v1(handle, (uint32_t)(data[3] % info.subsong_count));
    }

    /* Seek is capped to 10% of the duration (max 5s) so emulated seeking cannot
       turn one fuzz iteration into a multi-second decode. */
    if ((info.capabilities & (ORZ_CAP_SEEK | ORZ_CAP_SEEK_FAST_FORWARD)) && info.duration_seconds > 0.0) {
        double target = info.duration_seconds * 0.1;
        if (target > 5.0) target = 5.0;
        orz_decoder_seek(handle, (uint64_t)(target * 1000.0));
        orz_decoder_render_f32(handle, pcm, chunk_frames, &rendered);
    }

    orz_decoder_stats stats;
    memset(&stats, 0, sizeof(stats));
    stats.struct_size = (uint32_t)sizeof(stats);
    stats.abi_version = ORZ_ABI_VERSION;
    orz_decoder_get_stats(handle, &stats);

    /* reset exercises the re-create path with the retained input bytes. */
    if (data[4] & 1u) {
        orz_decoder_reset(handle);
        orz_decoder_render_f32(handle, pcm, chunk_frames, &rendered);
    }

    orz_decoder_destroy_v1(handle);
    return 0;
}

#ifndef ORZ_FUZZ_LIBFUZZER
/*
 * Standalone driver for hosts without a libFuzzer runtime (for example the
 * Xcode toolchain). It applies deterministic mutations to the seed corpus and
 * feeds them through LLVMFuzzerTestOneInput, so ASan/UBSan coverage is the same
 * as a real libFuzzer run — only the coverage-guided scheduling is missing.
 *
 *   orz_fuzz_decoder <corpus-dir> [--iters N] [--seed N]
 */
static uint32_t rng_state = 0x9e3779b9u;
static uint32_t next_random(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static uint8_t *read_whole(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return NULL; }
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return NULL; }
    uint8_t *data = (uint8_t *)malloc((size_t)length);
    if (!data) { fclose(file); return NULL; }
    if (fread(data, 1, (size_t)length, file) != (size_t)length) { free(data); fclose(file); return NULL; }
    fclose(file);
    *size = (size_t)length;
    return data;
}

static void mutate(uint8_t *data, size_t *size, size_t capacity) {
    switch (next_random() % 4u) {
        case 0: {  /* flip bits */
            unsigned edits = 1 + next_random() % 8u;
            for (unsigned i = 0; i < edits && *size; ++i) {
                size_t index = next_random() % *size;
                data[index] ^= (uint8_t)(1u << (next_random() % 8u));
            }
            break;
        }
        case 1: {  /* set a byte */
            if (*size) data[next_random() % *size] = (uint8_t)next_random();
            break;
        }
        case 2: {  /* truncate */
            if (*size > 40) *size = 40 + next_random() % (*size - 40);
            break;
        }
        default: {  /* duplicate a range */
            if (*size >= 8 && *size < capacity) {
                size_t from = next_random() % *size;
                size_t length = 1 + next_random() % (*size - from);
                if (length > capacity - *size) length = capacity - *size;
                memmove(data + *size, data + from, length);
                *size += length;
            }
            break;
        }
    }
}

#if !defined(_WIN32)
/*
 * Run one input in a child process so a crash or an infinite loop in a decoder
 * cannot take the whole fuzz run down. Returns 0 on success, 124 on timeout and
 * the signal/exit status otherwise.
 */
static int run_isolated(const uint8_t *data, size_t size, int timeout_ms) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        LLVMFuzzerTestOneInput(data, size);
        _exit(0);
    }
    int waited = 0;
    for (;;) {
        int status = 0;
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
            return WEXITSTATUS(status);
        }
        if (waited >= timeout_ms) {
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
            return 124;
        }
        usleep(1000);
        ++waited;
    }
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <corpus-dir> [--iters N] [--seed N]\n", argv[0]);
        return 2;
    }
    unsigned long long iterations = 2000;
    int timeout_ms = 5000;
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--iters")) iterations = strtoull(argv[i + 1], NULL, 10);
        else if (!strcmp(argv[i], "--seed")) rng_state = (uint32_t)strtoul(argv[i + 1], NULL, 10);
        else if (!strcmp(argv[i], "--timeout-ms")) timeout_ms = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--format")) forced_format = argv[i + 1];
        else { fprintf(stderr, "unknown option: %s\n", argv[i]); return 2; }
    }

    char command[1024];
    snprintf(command, sizeof(command), "ls -1 '%s' 2>/dev/null", argv[1]);
    FILE *list = popen(command, "r");
    if (!list) { fprintf(stderr, "cannot list %s\n", argv[1]); return 2; }

    size_t capacity = 256 * 1024;
    uint8_t *buffer = (uint8_t *)malloc(capacity);
    uint8_t *seed = (uint8_t *)malloc(capacity);
    if (!buffer || !seed) { free(buffer); free(seed); return 2; }

    unsigned long long runs = 0;
    char name[512];
    while (fgets(name, sizeof(name), list)) {
        size_t length = strcspn(name, "\r\n");
        name[length] = '\0';
        if (!length) continue;
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", argv[1], name);
        size_t seed_size = 0;
        uint8_t *seed_data = read_whole(path, &seed_size);
        if (!seed_data) continue;
        if (seed_size > capacity) seed_size = capacity;
        memcpy(seed, seed_data, seed_size);
        free(seed_data);

#if defined(_WIN32)
        LLVMFuzzerTestOneInput(seed, seed_size);
#else
        {
            int rc = run_isolated(seed, seed_size, timeout_ms);
            if (rc != 0) {
                fprintf(stderr, "fuzz: seed %s failed (rc=%d)\n", name, rc);
                return 3;
            }
        }
#endif
        ++runs;
        for (unsigned long long iteration = 0; iteration < iterations; ++iteration) {
            size_t size = seed_size;
            memcpy(buffer, seed, size);
            mutate(buffer, &size, capacity);
#if defined(_WIN32)
            LLVMFuzzerTestOneInput(buffer, size);
#else
            int rc = run_isolated(buffer, size, timeout_ms);
            if (rc != 0) {
                fprintf(stderr, "fuzz: mutation %llu of %s failed (rc=%d)\n",
                        iteration, name, rc);
                return 3;
            }
#endif
            ++runs;
        }
    }
    pclose(list);
    free(buffer);
    free(seed);
    printf("standalone fuzz done: %llu runs (seed=0x%08x)\n", runs, rng_state);
    return 0;
}
#endif
