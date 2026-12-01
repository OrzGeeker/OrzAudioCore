#ifndef ORZ_AUDIO_CORE_H
#define ORZ_AUDIO_CORE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(ORZ_AUDIO_CORE_SHARED)
#  ifdef ORZ_AUDIO_CORE_BUILD
#    define ORZ_API __declspec(dllexport)
#  else
#    define ORZ_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define ORZ_API __attribute__((visibility("default")))
#else
#  define ORZ_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define ORZ_ABI_VERSION_MAJOR 1u
#define ORZ_ABI_VERSION_MINOR 1u
#define ORZ_ABI_VERSION ((ORZ_ABI_VERSION_MAJOR << 16u) | ORZ_ABI_VERSION_MINOR)

typedef struct OrzDecoderHandle OrzDecoderHandle;

typedef enum orz_status {
    ORZ_OK = 0,
    ORZ_END_OF_STREAM = 1,
    ORZ_ERROR_INVALID_ARGUMENT = -1,
    ORZ_ERROR_UNSUPPORTED_FORMAT = -2,
    ORZ_ERROR_UNSUPPORTED_OPERATION = -3,
    ORZ_ERROR_CORRUPT_DATA = -4,
    ORZ_ERROR_OUT_OF_MEMORY = -5,
    ORZ_ERROR_CANCELLED = -6,
    ORZ_ERROR_INTERNAL = -7,
    ORZ_ERROR_ABI_MISMATCH = -8
} orz_status;

typedef enum orz_capability {
    ORZ_CAP_RENDER = 1u << 0u,
    ORZ_CAP_DURATION = 1u << 1u,
    ORZ_CAP_SEEK = 1u << 2u,
    ORZ_CAP_SUBSONG = 1u << 3u,
    ORZ_CAP_PROBE = 1u << 4u,
    ORZ_CAP_CONCURRENT_INSTANCES = 1u << 5u,
    /* ABI 1.1: `orz_decoder_seek()` works by re-creating the decoder and
       rendering forward when the backing library cannot seek. Clients that
       only need a working progress bar can treat it like ORZ_CAP_SEEK; clients
       that care about latency can check ORZ_CAP_SEEK first. */
    ORZ_CAP_SEEK_FAST_FORWARD = 1u << 6u
} orz_capability;

typedef struct orz_decoder_config {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t subsong;
    uint32_t reserved_flags;
    uint64_t max_input_bytes;
    uint64_t reserved[4];
} orz_decoder_config;

typedef struct orz_stream_info {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t sample_rate;
    uint32_t channels;
    double duration_seconds;
    uint32_t subsong_count;
    uint32_t capabilities;
    uint64_t reserved[4];
    /* ABI 1.1: the format actually used to open this stream. It can differ
       from the hint passed to create when the hint was missing or wrong.
       Only written when the caller's struct_size covers this field. */
    const char *format_id;
} orz_stream_info;

/* Per-subsong metadata. `title` may be NULL when the format has no names and
   `duration_seconds` may be negative when the format cannot report it without
   playback. Titles point into the decoder handle and stay valid until the next
   call on that handle (callers should copy them). */
typedef struct orz_subsong_info {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t index;
    uint32_t flags;
    double duration_seconds;
    const char *title;
    uint64_t reserved[4];
} orz_subsong_info;

#define ORZ_SUBSONG_FLAG_DEFAULT 1u

/* `orz_format_info.platform_flags` bit: skip this decoder when probing unknown
   input (see manifest `probe: false`). */
#define ORZ_PLATFORM_FLAG_NO_PROBE 0x10u

typedef struct orz_format_info {
    uint32_t struct_size;
    uint32_t abi_version;
    const char *format_id;
    const char *display_name;
    const char *decoder_id;
    const char *decoder_version;
    const char *category;
    uint32_t capabilities;
    /* Bit 0..2: native/wasm/mobile wrapper availability. Bit 4
       (ORZ_PLATFORM_FLAG_NO_PROBE): the decoder must only be opened with an
       explicit format hint; `orz_probe()`/hint fallback skip it because its
       parser is not safe on arbitrary bytes. */
    uint32_t platform_flags;
    uint64_t reserved[2];
    /* ABI 1.1: presentation bucket (`modules` / `retro` / `synth` /
       `standard` / `other`) so clients stop re-deriving it from `category`.
       Only written when the caller's struct_size covers this field. */
    const char *group;
} orz_format_info;

/* Per-handle counters for cross-platform pressure testing and baselines.
   Frames are decoder output frames (not bytes); `input_bytes` is the input the
   handle is decoding from. */
typedef struct orz_decoder_stats {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t render_calls;
    uint64_t rendered_frames;
    uint64_t seek_calls;
    uint64_t seek_fast_forward_calls;
    uint64_t subsong_selects;
    uint64_t end_of_stream_count;
    uint64_t input_bytes;
    uint64_t reserved[4];
} orz_decoder_stats;

typedef struct orz_probe_result {
    uint32_t struct_size;
    uint32_t abi_version;
    const char *format_id;
    uint32_t confidence;
    uint32_t reserved_flags;
    uint64_t reserved[2];
} orz_probe_result;

ORZ_API uint32_t orz_abi_version(void);
ORZ_API const char *orz_build_info(void);
ORZ_API const char *orz_status_message(orz_status status);
ORZ_API uint32_t orz_get_format_count(void);
ORZ_API orz_status orz_get_format_info(uint32_t index, orz_format_info *out_info);
ORZ_API orz_status orz_probe(const uint8_t *data, size_t size, const char *extension_hint,
                             orz_probe_result *out_result);

ORZ_API orz_status orz_decoder_create_memory(const uint8_t *data, size_t size,
                                              const char *format_hint,
                                              const orz_decoder_config *config,
                                              OrzDecoderHandle **out_decoder);
/* ABI 1.1: open directly from a file (memory-mapped where the platform allows
   it) so callers do not need to hold the whole input in RAM. `format_hint`
   may be NULL, in which case the SDK probes the registry. Returns
   ORZ_ERROR_UNSUPPORTED_OPERATION on Emscripten/WASM. */
ORZ_API orz_status orz_decoder_create_file_v1(const char *path, const char *format_hint,
                                              const orz_decoder_config *config,
                                              OrzDecoderHandle **out_decoder);
ORZ_API orz_status orz_decoder_get_stream_info(const OrzDecoderHandle *decoder,
                                                orz_stream_info *out_info);
/* ABI 1.1: metadata for one subsong. Index 0 is the default song. Returns
   ORZ_ERROR_INVALID_ARGUMENT for an out-of-range index and
   ORZ_ERROR_UNSUPPORTED_OPERATION when the format has no subsong concept. */
ORZ_API orz_status orz_get_subsong_info(const OrzDecoderHandle *decoder, uint32_t index,
                                        orz_subsong_info *out_info);
ORZ_API orz_status orz_decoder_get_stats(const OrzDecoderHandle *decoder,
                                         orz_decoder_stats *out_stats);
ORZ_API orz_status orz_decoder_render_f32(OrzDecoderHandle *decoder, float *output,
                                          uint32_t requested_frames,
                                          uint32_t *out_rendered_frames);
/* Seek semantics (ABI 1.1): `position_ms` beyond the reported duration is
   clamped to the end and still returns ORZ_OK. When the decoder cannot seek
   natively, the SDK re-creates it and renders forward to the target position
   (ORZ_CAP_SEEK_FAST_FORWARD); `orz_decoder_cancel()` aborts that work. */
ORZ_API orz_status orz_decoder_seek(OrzDecoderHandle *decoder, uint64_t position_ms);
ORZ_API orz_status orz_decoder_select_subsong_v1(OrzDecoderHandle *decoder, uint32_t subsong);
ORZ_API orz_status orz_decoder_reset(OrzDecoderHandle *decoder);
ORZ_API orz_status orz_decoder_cancel(OrzDecoderHandle *decoder);
ORZ_API void orz_decoder_destroy_v1(OrzDecoderHandle *decoder);

#ifdef __cplusplus
}
#endif
#endif
