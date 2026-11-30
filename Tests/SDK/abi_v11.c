/*
 * ABI 1.1 consumer checks: file-backed creation, hint-is-a-hint probing,
 * stream format reporting, subsong metadata and structure-size compatibility.
 *
 * Usage: orz_abi_v11 [fixture-directory]
 * The directory defaults to Tests/conformance/fixtures/xm and must contain at
 * least one module file.
 */
#include <assert.h>
#include <dirent.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "orz_audio_core.h"

#if defined(_WIN32)
#define ORZ_DIR_SEPARATOR "\\"
#else
#define ORZ_DIR_SEPARATOR "/"
#endif

static int collect_first_file(const char *directory, char *out, size_t capacity) {
#if defined(_WIN32)
    /* The CI matrix builds this consumer on Windows too; keep it simple by
       requiring an explicit file path there. */
    (void)directory;
    (void)out;
    (void)capacity;
    return -1;
#else
    DIR *dir = opendir(directory);
    if (!dir) return -1;
    struct dirent *entry = NULL;
    int found = -1;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        snprintf(out, capacity, "%s" ORZ_DIR_SEPARATOR "%s", directory, entry->d_name);
        struct stat info;
        if (stat(out, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 32) {
            found = 0;
            break;
        }
    }
    closedir(dir);
    return found;
#endif
}

static void init_config(orz_decoder_config *config) {
    memset(config, 0, sizeof(*config));
    config->struct_size = (uint32_t)sizeof(*config);
    config->abi_version = ORZ_ABI_VERSION;
}

int main(int argc, char **argv) {
    const char *directory = argc > 1 ? argv[1] : "Tests/conformance/fixtures/xm";
    char path[1024];
    if (collect_first_file(directory, path, sizeof(path)) != 0) {
        fprintf(stderr, "no fixture found in %s\n", directory);
        return 2;
    }

    /* Missing files must not create a handle. */
    OrzDecoderHandle *missing = NULL;
    assert(orz_decoder_create_file_v1("/nonexistent/orz-fixture.mod", "mod", NULL, &missing) ==
           ORZ_ERROR_INVALID_ARGUMENT);
    assert(missing == NULL);

    /* create_file_v1: the hint decides the decoder, and rendering works. */
    OrzDecoderHandle *handle = NULL;
    assert(orz_decoder_create_file_v1(path, "xm", NULL, &handle) == ORZ_OK);
    assert(handle != NULL);

    orz_stream_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    info.abi_version = ORZ_ABI_VERSION;
    assert(orz_decoder_get_stream_info(handle, &info) == ORZ_OK);
    assert(info.sample_rate > 0 && info.channels > 0);
    assert(info.format_id != NULL && strcmp(info.format_id, "xm") == 0);
    assert(info.capabilities & ORZ_CAP_SEEK_FAST_FORWARD);
    assert(info.group != NULL && strcmp(info.group, "modules") == 0);

    /* Older callers declare the pre-1.1 struct_size and must keep working. */
    {
        unsigned char storage[sizeof(orz_stream_info) + 32];
        memset(storage, 0xAA, sizeof(storage));
        orz_stream_info *legacy = (orz_stream_info *)storage;
        legacy->struct_size = (uint32_t)offsetof(orz_stream_info, format_id);
        legacy->abi_version = ORZ_ABI_VERSION;
        assert(orz_decoder_get_stream_info(handle, legacy) == ORZ_OK);
        assert(legacy->sample_rate == info.sample_rate);
        assert(legacy->channels == info.channels);
        /* Bytes past the declared struct must be untouched. */
        assert(storage[offsetof(orz_stream_info, format_id)] == 0xAA);

        /* Format info has the same append-only rule for `group`. */
        unsigned char format_storage[sizeof(orz_format_info) + 32];
        memset(format_storage, 0xAA, sizeof(format_storage));
        orz_format_info *legacy_format = (orz_format_info *)format_storage;
        legacy_format->struct_size = (uint32_t)offsetof(orz_format_info, group);
        legacy_format->abi_version = ORZ_ABI_VERSION;
        assert(orz_get_format_info(0, legacy_format) == ORZ_OK);
        assert(legacy_format->capabilities != 0);
        assert(format_storage[offsetof(orz_format_info, group)] == 0xAA);
    }

    float pcm[2 * 64];
    uint32_t rendered = 0;
    assert(orz_decoder_render_f32(handle, pcm, 64, &rendered) == ORZ_OK);
    assert(rendered > 0);

    /* Native seek on libopenmpt, plus out-of-range clamping. */
    assert(orz_decoder_seek(handle, 0) == ORZ_OK);
    assert(orz_decoder_seek(handle, (uint64_t)(info.duration_seconds * 1000.0) + 60000u) == ORZ_OK);

    /* Per-handle counters (ABI 1.1). */
    {
        orz_decoder_stats stats;
        memset(&stats, 0, sizeof(stats));
        stats.struct_size = (uint32_t)sizeof(stats);
        stats.abi_version = ORZ_ABI_VERSION;
        assert(orz_decoder_get_stats(handle, &stats) == ORZ_OK);
        assert(stats.render_calls == 1);
        assert(stats.rendered_frames == rendered);
        assert(stats.input_bytes > 0);
        assert(stats.seek_calls == 2);
    }

    /* Subsong metadata: index 0 exists, out-of-range is rejected. */
    orz_subsong_info subsong;
    memset(&subsong, 0, sizeof(subsong));
    subsong.struct_size = (uint32_t)sizeof(subsong);
    subsong.abi_version = ORZ_ABI_VERSION;
    assert(orz_get_subsong_info(handle, 0, &subsong) == ORZ_OK);
    assert(subsong.index == 0);
    assert(subsong.flags & ORZ_SUBSONG_FLAG_DEFAULT);
    assert(subsong.duration_seconds > 0.0);
    assert(orz_get_subsong_info(handle, info.subsong_count, &subsong) ==
           ORZ_ERROR_INVALID_ARGUMENT);
    orz_decoder_destroy_v1(handle);

    /* The hint is a hint: a wrong label falls back to probing, and the stream
       reports the format that actually opened. */
    OrzDecoderHandle *mislabelled = NULL;
    orz_status status = orz_decoder_create_file_v1(path, "nsf", NULL, &mislabelled);
    if (status == ORZ_OK) {
        orz_stream_info detected;
        memset(&detected, 0, sizeof(detected));
        detected.struct_size = (uint32_t)sizeof(detected);
        detected.abi_version = ORZ_ABI_VERSION;
        assert(orz_decoder_get_stream_info(mislabelled, &detected) == ORZ_OK);
        assert(detected.format_id != NULL);
        assert(strcmp(detected.format_id, "nsf") != 0);
        orz_decoder_destroy_v1(mislabelled);
    }

    /* NULL hints mean "detect from data". */
    OrzDecoderHandle *detected = NULL;
    if (orz_decoder_create_file_v1(path, NULL, NULL, &detected) == ORZ_OK) {
        orz_stream_info detected_info;
        memset(&detected_info, 0, sizeof(detected_info));
        detected_info.struct_size = (uint32_t)sizeof(detected_info);
        detected_info.abi_version = ORZ_ABI_VERSION;
        assert(orz_decoder_get_stream_info(detected, &detected_info) == ORZ_OK);
        assert(detected_info.format_id != NULL);
        orz_decoder_destroy_v1(detected);
    }

    return 0;
}
