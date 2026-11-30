/*
 * ABI 1.1 consumer checks: file-backed creation, hint-is-a-hint probing,
 * stream format reporting, subsong metadata, handle stats and structure-size
 * compatibility.
 *
 * Self-contained on purpose: the conformance fixtures are not committed (they
 * are fetched by script/fetch-conformance-fixtures.mjs), so the test writes a
 * minimal MIDI file into the CWD and opens it through the file API. That also
 * keeps the test runnable on Windows, where dirent.h does not exist.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "orz_audio_core.h"

static const unsigned char midi_fixture[] = {
    'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96,
    'M','T','r','k', 0,0,0,15,
    0,0xC0,0,
    0,0x90,60,100,
    96,0x80,60,0,
    0,0xFF,0x2F,0
};

static const char *fixture_path = ".orz_abi_v11_fixture.mid";

/* Explicit checks instead of assert(): CI builds Release/RelWithDebInfo, and a
   failure should say what broke, not just abort. */
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "abi_v11 check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            cleanup(); \
            return 1; \
        } \
    } while (0)

static void cleanup(void) {
    remove(fixture_path);
}

static int write_fixture(void) {
    FILE *file = fopen(fixture_path, "wb");
    CHECK(file != NULL);
    size_t written = fwrite(midi_fixture, 1, sizeof(midi_fixture), file);
    fclose(file);
    CHECK(written == sizeof(midi_fixture));
    return 0;
}

int main(void) {
    CHECK(write_fixture() == 0);

    /* Missing files must not create a handle. */
    OrzDecoderHandle *missing = NULL;
    CHECK(orz_decoder_create_file_v1("/nonexistent/orz-fixture.mid", "mid", NULL, &missing) ==
           ORZ_ERROR_INVALID_ARGUMENT);
    CHECK(missing == NULL);

    /* create_file_v1: the hint decides the decoder, and rendering works. */
    OrzDecoderHandle *handle = NULL;
    CHECK(orz_decoder_create_file_v1(fixture_path, "mid", NULL, &handle) == ORZ_OK);
    CHECK(handle != NULL);

    orz_stream_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    info.abi_version = ORZ_ABI_VERSION;
    CHECK(orz_decoder_get_stream_info(handle, &info) == ORZ_OK);
    CHECK(info.sample_rate > 0 && info.channels > 0);
    CHECK(info.format_id != NULL && strcmp(info.format_id, "mid") == 0);
    /* ABI 1.1: MIDI declares no seek (fast-forward would be too slow). */
    CHECK((info.capabilities & (ORZ_CAP_SEEK | ORZ_CAP_SEEK_FAST_FORWARD)) == 0);

    /* Older callers declare the pre-1.1 struct_size and must keep working. */
    {
        unsigned char storage[sizeof(orz_stream_info) + 32];
        memset(storage, 0xAA, sizeof(storage));
        orz_stream_info *legacy = (orz_stream_info *)storage;
        legacy->struct_size = (uint32_t)offsetof(orz_stream_info, format_id);
        legacy->abi_version = ORZ_ABI_VERSION;
        CHECK(orz_decoder_get_stream_info(handle, legacy) == ORZ_OK);
        CHECK(legacy->sample_rate == info.sample_rate);
        CHECK(legacy->channels == info.channels);
        /* Bytes past the declared struct must be untouched. */
        CHECK(storage[offsetof(orz_stream_info, format_id)] == 0xAA);

        /* Format info has the same append-only rule for `group`. */
        unsigned char format_storage[sizeof(orz_format_info) + 32];
        memset(format_storage, 0xAA, sizeof(format_storage));
        orz_format_info *legacy_format = (orz_format_info *)format_storage;
        legacy_format->struct_size = (uint32_t)offsetof(orz_format_info, group);
        legacy_format->abi_version = ORZ_ABI_VERSION;
        CHECK(orz_get_format_info(0, legacy_format) == ORZ_OK);
        CHECK(legacy_format->capabilities != 0);
        CHECK(format_storage[offsetof(orz_format_info, group)] == 0xAA);
    }

    float pcm[2 * 64];
    uint32_t rendered = 0;
    CHECK(orz_decoder_render_f32(handle, pcm, 64, &rendered) == ORZ_OK);
    CHECK(rendered > 0);

    /* Seek is refused for formats that do not advertise navigation. */
    CHECK(orz_decoder_seek(handle, 0) == ORZ_ERROR_UNSUPPORTED_OPERATION);

    /* Format groups come from the manifest, not from `category` mapping. */
    {
        uint32_t count = orz_get_format_count();
        int found_mid = 0;
        for (uint32_t index = 0; index < count; ++index) {
            orz_format_info format;
            memset(&format, 0, sizeof(format));
            format.struct_size = (uint32_t)sizeof(format);
            format.abi_version = ORZ_ABI_VERSION;
            orz_status format_status = orz_get_format_info(index, &format);
            if (format_status != ORZ_OK) {
                fprintf(stderr, "abi_v11: orz_get_format_info(%u) returned %d (%s), count=%u\n",
                        index, (int)format_status, orz_status_message(format_status), count);
            }
            CHECK(format_status == ORZ_OK);
            if (!format.format_id || !format.group) {
                fprintf(stderr, "abi_v11: format index %u has id=%p group=%p\n", index,
                        (const void *)format.format_id, (const void *)format.group);
            }
            CHECK(format.group != NULL && format.group[0] != '\0');
            if (strcmp(format.format_id, "mid") == 0) {
                found_mid = 1;
                CHECK(strcmp(format.group, "synth") == 0);
            }
        }
        CHECK(found_mid);
    }

    /* Per-handle counters (ABI 1.1). */
    {
        orz_decoder_stats stats;
        memset(&stats, 0, sizeof(stats));
        stats.struct_size = (uint32_t)sizeof(stats);
        stats.abi_version = ORZ_ABI_VERSION;
        CHECK(orz_decoder_get_stats(handle, &stats) == ORZ_OK);
        CHECK(stats.render_calls == 1);
        CHECK(stats.rendered_frames == rendered);
        CHECK(stats.input_bytes == sizeof(midi_fixture));
        CHECK(stats.seek_calls == 0);
    }

    /* Subsong metadata: index 0 exists, out-of-range is rejected. */
    orz_subsong_info subsong;
    memset(&subsong, 0, sizeof(subsong));
    subsong.struct_size = (uint32_t)sizeof(subsong);
    subsong.abi_version = ORZ_ABI_VERSION;
    CHECK(orz_get_subsong_info(handle, 0, &subsong) == ORZ_OK);
    CHECK(subsong.index == 0);
    CHECK(subsong.flags & ORZ_SUBSONG_FLAG_DEFAULT);
    CHECK(subsong.duration_seconds > 0.0);
    CHECK(orz_get_subsong_info(handle, info.subsong_count, &subsong) ==
           ORZ_ERROR_INVALID_ARGUMENT);
    orz_decoder_destroy_v1(handle);

    /* The hint is a hint: a wrong label falls back to probing, and the stream
       reports the format that actually opened. */
    OrzDecoderHandle *mislabelled = NULL;
    orz_status status = orz_decoder_create_file_v1(fixture_path, "no-such-format", NULL, &mislabelled);
    if (status == ORZ_OK) {
        orz_stream_info detected;
        memset(&detected, 0, sizeof(detected));
        detected.struct_size = (uint32_t)sizeof(detected);
        detected.abi_version = ORZ_ABI_VERSION;
        CHECK(orz_decoder_get_stream_info(mislabelled, &detected) == ORZ_OK);
        CHECK(detected.format_id != NULL && strcmp(detected.format_id, "mid") == 0);
        orz_decoder_destroy_v1(mislabelled);
    }

    /* NULL hints mean "detect from data". */
    OrzDecoderHandle *detected = NULL;
    if (orz_decoder_create_file_v1(fixture_path, NULL, NULL, &detected) == ORZ_OK) {
        orz_stream_info detected_info;
        memset(&detected_info, 0, sizeof(detected_info));
        detected_info.struct_size = (uint32_t)sizeof(detected_info);
        detected_info.abi_version = ORZ_ABI_VERSION;
        CHECK(orz_decoder_get_stream_info(detected, &detected_info) == ORZ_OK);
        CHECK(detected_info.format_id != NULL);
        orz_decoder_destroy_v1(detected);
    }

    remove(fixture_path);
    return 0;
}
