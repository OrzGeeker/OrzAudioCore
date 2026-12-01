#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include "audio_engine.h"
#include "orz_audio_core.h"
#include "decoder_registry.h"
#include "build_info.generated.h"

#if !defined(__EMSCRIPTEN__)
#  if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#      define WIN32_LEAN_AND_MEAN
#    endif
#    include <windows.h>
#  else
#    include <fcntl.h>
#    include <sys/mman.h>
#    include <sys/stat.h>
#    include <unistd.h>
#  endif
#endif

static const Decoder *find_decoder(const char *format) {
    const OrzDecoderDescriptor *entry = orz_registry_find(format);
    return entry ? entry->decoder : NULL;
}

// ── 当前活跃解码器 ──

// Where the decoder's input bytes come from. The handle keeps the bytes alive
// for `orz_decoder_reset()` and for the fast-forward seek path.
typedef struct OrzFileInput {
    void *base;
    size_t size;
    int heap;  // 1 when base came from malloc (mapping fallback)
#if defined(_WIN32)
    HANDLE file;
    HANDLE mapping;
#else
    int fd;
#endif
} OrzFileInput;

struct OrzDecoderHandle {
    const Decoder *decoder;
    void *context;
    const unsigned char *source_data;
    size_t source_size;
    unsigned char *owned_data;
    size_t owned_size;
    OrzFileInput *file_input;
    char format[16];
    uint32_t selected_subsong;
    atomic_int cancelled;
    // ABI 1.1 stats. Calls on one handle are serialized by contract, so plain
    // counters are enough; `cancel` runs cross-thread but never touches them.
    uint64_t stat_render_calls;
    uint64_t stat_rendered_frames;
    uint64_t stat_seek_calls;
    uint64_t stat_fast_forward_seeks;
    uint64_t stat_subsong_selects;
    uint64_t stat_end_of_stream;
    uint64_t stat_input_bytes;
};

static OrzDecoderHandle *active = NULL;

// Deprecated compatibility symbol referenced by the old AdPlug singleton
// wrapper. The v1 ABI always passes the format directly to create().
const char *orz_current_format = NULL;

// Deprecated compatibility hook. The registry is immutable in ABI v1.
void orz_register_decoder(const char *extensions, const Decoder *decoder) {
    (void)extensions;
    (void)decoder;
}

// 外部注册函数（在 audio_engine.c 中定义）
extern void register_all(void);

// ── 统一入口 ──

EMSCRIPTEN_KEEPALIVE
int orz_load(const char *format, const unsigned char *data, int len) {
    orz_destroy();
    active = orz_decoder_create(format, data, len);
    return active != NULL;
}

EMSCRIPTEN_KEEPALIVE
double orz_get_duration() {
    return orz_decoder_get_duration(active);
}

EMSCRIPTEN_KEEPALIVE
int orz_get_sample_rate() {
    return orz_decoder_get_sample_rate(active);
}

EMSCRIPTEN_KEEPALIVE
int orz_get_channels() {
    return orz_decoder_get_channels(active);
}

EMSCRIPTEN_KEEPALIVE
int orz_render(float *out, int frames) {
    return orz_decoder_render(active, out, frames);
}

EMSCRIPTEN_KEEPALIVE
void orz_destroy() {
    orz_decoder_destroy(active);
    active = NULL;
}

EMSCRIPTEN_KEEPALIVE
int orz_can_decode(const char *format) {
    return find_decoder(format) != NULL;
}

// ── Handle construction ──

static OrzDecoderHandle *create_with_descriptor(const OrzDecoderDescriptor *entry,
                                               const unsigned char *data, size_t size) {
    if (!entry || !entry->decoder || !entry->decoder->create) return NULL;
    if (!data || size < 32u || size > (size_t)INT_MAX) return NULL;

    OrzDecoderHandle *handle = (OrzDecoderHandle *)calloc(1, sizeof(*handle));
    if (!handle) return NULL;
    handle->decoder = entry->decoder;
    handle->context = entry->decoder->create(entry->format_id, data, (int)size);
    if (!handle->context) { free(handle); return NULL; }
    strncpy(handle->format, entry->format_id, sizeof(handle->format) - 1u);
    atomic_init(&handle->cancelled, 0);
    return handle;
}

// `format_hint` is a hint, not a command (ABI 1.1): when it is unknown or the
// hinted decoder rejects the data, probe the rest of the registry instead of
// failing. This keeps clients working with a wrong `fileFormat` label.
static OrzDecoderHandle *create_resolved(const char *format_hint,
                                        const unsigned char *data, size_t size,
                                        const OrzDecoderDescriptor **out_entry) {
    if (out_entry) *out_entry = NULL;
    const OrzDecoderDescriptor *hinted = orz_registry_find(format_hint);
    if (hinted) {
        OrzDecoderHandle *handle = create_with_descriptor(hinted, data, size);
        if (handle) {
            if (out_entry) *out_entry = hinted;
            return handle;
        }
    }
    for (uint32_t i = 0; i < orz_registry_count(); ++i) {
        const OrzDecoderDescriptor *candidate = orz_registry_at(i);
        if (candidate == hinted) continue;
        // Formats whose parser cannot safely see arbitrary bytes are never used
        // as a fallback; the caller's hint must name them explicitly.
        if (candidate->platform_flags & ORZ_PLATFORM_FLAG_NO_PROBE) continue;
        OrzDecoderHandle *handle = create_with_descriptor(candidate, data, size);
        if (handle) {
            if (out_entry) *out_entry = candidate;
            return handle;
        }
    }
    return NULL;
}

EMSCRIPTEN_KEEPALIVE
OrzDecoderHandle *orz_decoder_create(const char *format, const unsigned char *data, int len) {
    // Bound untrusted inputs before any third-party parser sees them. The
    // public ABI uses signed int lengths, and no supported music format needs
    // hundreds of MiB of in-memory module data.
    if (len < 32 || len > 512 * 1024 * 1024) return NULL;
    return create_with_descriptor(orz_registry_find(format), data, (size_t)len);
}

EMSCRIPTEN_KEEPALIVE
double orz_decoder_get_duration(const OrzDecoderHandle *handle) {
    if (!handle) return 0.0;
    return handle->decoder->context_get_duration(handle->context);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_get_sample_rate(const OrzDecoderHandle *handle) {
    if (!handle) return 0;
    return handle->decoder->context_get_sample_rate(handle->context);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_get_channels(const OrzDecoderHandle *handle) {
    if (!handle) return 0;
    return handle->decoder->context_get_channels(handle->context);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_render(OrzDecoderHandle *handle, float *out, int frames) {
    // Every decoder outputs at most stereo float32. Prevent frames*2 and byte
    // count overflow in backend scratch-buffer calculations.
    if (!handle || !out || frames <= 0 || frames > INT_MAX / 2) return 0;
    if (atomic_load(&handle->cancelled)) return 0;
    return handle->decoder->context_render(handle->context, out, frames);
}

#if !defined(__EMSCRIPTEN__)

static void close_file_input(OrzFileInput *input) {
    if (!input) return;
    if (input->heap) {
        free(input->base);
#if defined(_WIN32)
        if (input->file && input->file != INVALID_HANDLE_VALUE) CloseHandle(input->file);
#else
        if (input->fd >= 0) close(input->fd);
#endif
        free(input);
        return;
    }
#if defined(_WIN32)
    if (input->base) UnmapViewOfFile(input->base);
    if (input->mapping) CloseHandle(input->mapping);
    if (input->file && input->file != INVALID_HANDLE_VALUE) CloseHandle(input->file);
#else
    if (input->base && input->base != MAP_FAILED) munmap(input->base, input->size);
    if (input->fd >= 0) close(input->fd);
#endif
    free(input);
}

#if defined(_WIN32)
static wchar_t *utf8_to_wide(const char *path) {
    int needed = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
    if (!wide) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, needed)) { free(wide); return NULL; }
    return wide;
}
#endif

// Maps `path` read-only. On platforms/filesystems where mapping is not
// possible the caller falls back to reading the file into owned memory.
static OrzFileInput *map_file_input(const char *path, size_t *out_size) {
    OrzFileInput *input = (OrzFileInput *)calloc(1, sizeof(*input));
    if (!input) return NULL;
    input->size = 0;
#if defined(_WIN32)
    input->file = INVALID_HANDLE_VALUE;
    wchar_t *wide = utf8_to_wide(path);
    if (!wide) { free(input); return NULL; }
    input->file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide);
    if (input->file == INVALID_HANDLE_VALUE) { free(input); return NULL; }
    LARGE_INTEGER file_size;
    if (!GetFileSizeEx(input->file, &file_size) || file_size.QuadPart < 0 ||
        file_size.QuadPart > (LONGLONG)SIZE_MAX) {
        close_file_input(input);
        return NULL;
    }
    input->size = (size_t)file_size.QuadPart;
    if (input->size < 32u) { close_file_input(input); return NULL; }
    input->mapping = CreateFileMappingW(input->file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!input->mapping) { close_file_input(input); return NULL; }
    input->base = MapViewOfFile(input->mapping, FILE_MAP_READ, 0, 0, 0);
    if (!input->base) { close_file_input(input); return NULL; }
#else
    input->fd = open(path, O_RDONLY);
    if (input->fd < 0) { free(input); return NULL; }
    struct stat info;
    if (fstat(input->fd, &info) != 0 || info.st_size < 0 ||
        (uintmax_t)info.st_size > (uintmax_t)SIZE_MAX) {
        close_file_input(input);
        return NULL;
    }
    input->size = (size_t)info.st_size;
    if (input->size < 32u) { close_file_input(input); return NULL; }
    void *base = mmap(NULL, input->size, PROT_READ, MAP_PRIVATE, input->fd, 0);
    if (base == MAP_FAILED) { close_file_input(input); return NULL; }
    input->base = base;
#endif
    *out_size = input->size;
    return input;
}

static unsigned char *read_file_bytes(const char *path, size_t *out_size) {
#if defined(_WIN32)
    wchar_t *wide = utf8_to_wide(path);
    if (!wide) return NULL;
    FILE *_f = _wfopen(wide, L"rb");
    free(wide);
    if (!_f) return NULL;
#else
    FILE *_f = fopen(path, "rb");
    if (!_f) return NULL;
#endif
    if (fseek(_f, 0, SEEK_END) != 0) { fclose(_f); return NULL; }
    long length = ftell(_f);
    if (length < 0 || fseek(_f, 0, SEEK_SET) != 0) { fclose(_f); return NULL; }
    unsigned char *buffer = (unsigned char *)malloc((size_t)length);
    if (!buffer) { fclose(_f); return NULL; }
    size_t read = fread(buffer, 1, (size_t)length, _f);
    fclose(_f);
    if (read != (size_t)length) { free(buffer); return NULL; }
    *out_size = (size_t)length;
    return buffer;
}

static OrzFileInput *file_input_open(const char *path, size_t *out_size) {
    OrzFileInput *mapped = map_file_input(path, out_size);
    if (mapped) return mapped;
    // Fallback: read into owned memory so network/odd filesystems still work.
    size_t size = 0;
    unsigned char *bytes = read_file_bytes(path, &size);
    if (!bytes) return NULL;
    OrzFileInput *input = (OrzFileInput *)calloc(1, sizeof(*input));
    if (!input) { free(bytes); return NULL; }
    input->base = bytes;
    input->size = size;
    input->heap = 1;
#if defined(_WIN32)
    input->file = INVALID_HANDLE_VALUE;
#else
    input->fd = -1;
#endif
    *out_size = size;
    return input;
}

#else /* __EMSCRIPTEN__ */

static void close_file_input(OrzFileInput *input) { free(input); }

#endif

static void release_input(OrzDecoderHandle *handle) {
    if (handle->file_input) {
        close_file_input(handle->file_input);
        handle->file_input = NULL;
    }
    free(handle->owned_data);
    handle->owned_data = NULL;
    handle->owned_size = 0;
    handle->source_data = NULL;
    handle->source_size = 0;
}

EMSCRIPTEN_KEEPALIVE
void orz_decoder_destroy(OrzDecoderHandle *handle) {
    if (!handle) return;
    if (handle->context) handle->decoder->context_destroy(handle->context);
    release_input(handle);
    free(handle);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_get_subsong_count(const OrzDecoderHandle *handle) {
    if (!handle || !handle->context || !handle->decoder->context_get_subsong_count) return -1;
    return handle->decoder->context_get_subsong_count(handle->context);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_select_subsong(OrzDecoderHandle *handle, int subsong) {
    if (!handle || !handle->context || !handle->decoder->context_select_subsong || subsong < 0) return -1;
    return handle->decoder->context_select_subsong(handle->context, subsong);
}

EMSCRIPTEN_KEEPALIVE
int orz_decoder_seek_ms(OrzDecoderHandle *handle, int position_ms) {
    if (!handle || !handle->context || !handle->decoder->context_seek_ms || position_ms < 0) return -1;
    return handle->decoder->context_seek_ms(handle->context, position_ms);
}

// ── Stable OrzAudioCore ABI v1 ──

uint32_t orz_abi_version(void) { return ORZ_ABI_VERSION; }

const char *orz_build_info(void) {
    return ORZ_BUILD_INFO_JSON;
}

const char *orz_status_message(orz_status status) {
    switch (status) {
        case ORZ_OK: return "success";
        case ORZ_END_OF_STREAM: return "end of stream";
        case ORZ_ERROR_INVALID_ARGUMENT: return "invalid argument";
        case ORZ_ERROR_UNSUPPORTED_FORMAT: return "unsupported format";
        case ORZ_ERROR_UNSUPPORTED_OPERATION: return "unsupported operation";
        case ORZ_ERROR_CORRUPT_DATA: return "corrupt or unrecognized audio data";
        case ORZ_ERROR_OUT_OF_MEMORY: return "out of memory";
        case ORZ_ERROR_CANCELLED: return "operation cancelled";
        case ORZ_ERROR_INTERNAL: return "internal decoder error";
        case ORZ_ERROR_ABI_MISMATCH: return "ABI version or structure size mismatch";
        default: return "unknown status";
    }
}

uint32_t orz_get_format_count(void) { return orz_registry_count(); }

static int valid_struct(uint32_t size, uint32_t version, size_t required) {
    return size >= required && (version >> 16u) == ORZ_ABI_VERSION_MAJOR;
}

// Structure fields may be appended in a minor ABI bump. Accept older
// (smaller) structs and never write past what the caller declared.
static size_t bounded_size(uint32_t declared, size_t full) {
    return declared < full ? (size_t)declared : full;
}

#define ORZ_FIELD_FITS(declared, type, field) \
    ((size_t)(declared) >= offsetof(type, field) + sizeof(((type *)0)->field))

// Format capabilities come from the generated manifest. ORZ_CAP_SEEK means a
// native/library seek; ORZ_CAP_SEEK_FAST_FORWARD means the dispatcher can
// re-create the decoder and render forward, which is only advertised for
// formats where that is fast enough to be usable from a progress bar.
static uint32_t effective_capabilities(const OrzDecoderDescriptor *entry) {
    return entry ? entry->capabilities : ORZ_CAP_RENDER;
}

orz_status orz_get_format_info(uint32_t index, orz_format_info *out_info) {
    if (!out_info) return ORZ_ERROR_INVALID_ARGUMENT;
    // `group` was appended in ABI 1.1: older callers declare a smaller struct.
    if (out_info->struct_size < (uint32_t)offsetof(orz_format_info, group) ||
        (out_info->abi_version >> 16u) != ORZ_ABI_VERSION_MAJOR)
        return ORZ_ERROR_ABI_MISMATCH;
    const OrzDecoderDescriptor *entry = orz_registry_at(index);
    if (!entry) return ORZ_ERROR_INVALID_ARGUMENT;
    uint32_t size = out_info->struct_size;
    memset(out_info, 0, bounded_size(size, sizeof(*out_info)));
    out_info->struct_size = size;
    out_info->abi_version = ORZ_ABI_VERSION;
    out_info->format_id = entry->format_id;
    out_info->display_name = entry->display_name;
    out_info->decoder_id = entry->decoder_id;
    out_info->decoder_version = entry->decoder_version;
    out_info->category = entry->category;
    out_info->capabilities = effective_capabilities(entry);
    out_info->platform_flags = entry->platform_flags;
    if (ORZ_FIELD_FITS(size, orz_format_info, group)) out_info->group = entry->group;
    return ORZ_OK;
}

orz_status orz_decoder_create_memory(const uint8_t *data, size_t size, const char *format_hint,
                                     const orz_decoder_config *config,
                                     OrzDecoderHandle **out_decoder) {
    if (!out_decoder) return ORZ_ERROR_INVALID_ARGUMENT;
    *out_decoder = NULL;
    if (!data || size < 32u || size > (size_t)INT_MAX)
        return ORZ_ERROR_INVALID_ARGUMENT;
    uint64_t max_size = 512ull * 1024ull * 1024ull;
    uint32_t subsong = 0;
    if (config) {
        if (!valid_struct(config->struct_size, config->abi_version, sizeof(*config)))
            return ORZ_ERROR_ABI_MISMATCH;
        if (config->max_input_bytes) max_size = config->max_input_bytes;
        subsong = config->subsong;
    }
    if ((uint64_t)size > max_size) return ORZ_ERROR_INVALID_ARGUMENT;

    const OrzDecoderDescriptor *entry = NULL;
    // Bounded probing needs a NULL hint to mean "detect from data".
    OrzDecoderHandle *handle = create_resolved(format_hint, data, size, &entry);
    if (!handle) {
        return orz_registry_find(format_hint) ? ORZ_ERROR_CORRUPT_DATA
                                              : ORZ_ERROR_UNSUPPORTED_FORMAT;
    }
    unsigned char *copy = (unsigned char *)malloc(size);
    if (!copy) { orz_decoder_destroy(handle); return ORZ_ERROR_OUT_OF_MEMORY; }
    memcpy(copy, data, size);
    handle->owned_data = copy;
    handle->owned_size = size;
    handle->source_data = copy;
    handle->source_size = size;
    handle->stat_input_bytes = (uint64_t)size;
    if (subsong > 0) {
        if (orz_decoder_select_subsong(handle, (int)subsong) != 0) {
            orz_decoder_destroy(handle);
            return ORZ_ERROR_UNSUPPORTED_OPERATION;
        }
        handle->selected_subsong = subsong;
    }
    *out_decoder = handle;
    return ORZ_OK;
}

orz_status orz_decoder_create_file_v1(const char *path, const char *format_hint,
                                     const orz_decoder_config *config,
                                     OrzDecoderHandle **out_decoder) {
    if (!out_decoder) return ORZ_ERROR_INVALID_ARGUMENT;
    *out_decoder = NULL;
    if (!path) return ORZ_ERROR_INVALID_ARGUMENT;
#if defined(__EMSCRIPTEN__)
    (void)format_hint; (void)config;
    return ORZ_ERROR_UNSUPPORTED_OPERATION;
#else
    uint64_t max_size = 512ull * 1024ull * 1024ull;
    uint32_t subsong = 0;
    if (config) {
        if (!valid_struct(config->struct_size, config->abi_version, sizeof(*config)))
            return ORZ_ERROR_ABI_MISMATCH;
        if (config->max_input_bytes) max_size = config->max_input_bytes;
        subsong = config->subsong;
    }

    size_t size = 0;
    OrzFileInput *input = file_input_open(path, &size);
    if (!input) return ORZ_ERROR_INVALID_ARGUMENT;
    if (size < 32u || (uint64_t)size > max_size) { close_file_input(input); return ORZ_ERROR_INVALID_ARGUMENT; }

    const OrzDecoderDescriptor *entry = NULL;
    OrzDecoderHandle *handle =
        create_resolved(format_hint, (const unsigned char *)input->base, size, &entry);
    if (!handle) {
        close_file_input(input);
        return orz_registry_find(format_hint) ? ORZ_ERROR_CORRUPT_DATA
                                              : ORZ_ERROR_UNSUPPORTED_FORMAT;
    }
    handle->file_input = input;
    handle->source_data = (const unsigned char *)input->base;
    handle->source_size = size;
    handle->stat_input_bytes = (uint64_t)size;
    if (subsong > 0) {
        if (orz_decoder_select_subsong(handle, (int)subsong) != 0) {
            orz_decoder_destroy(handle);
            return ORZ_ERROR_UNSUPPORTED_OPERATION;
        }
        handle->selected_subsong = subsong;
    }
    *out_decoder = handle;
    return ORZ_OK;
#endif
}

orz_status orz_probe(const uint8_t *data, size_t size, const char *extension_hint,
                     orz_probe_result *out_result) {
    if (!data || !out_result) return ORZ_ERROR_INVALID_ARGUMENT;
    if (!valid_struct(out_result->struct_size, out_result->abi_version, sizeof(*out_result)))
        return ORZ_ERROR_ABI_MISMATCH;
    uint32_t result_size = out_result->struct_size;
    memset(out_result, 0, sizeof(*out_result));
    out_result->struct_size = result_size;
    out_result->abi_version = ORZ_ABI_VERSION;
    const OrzDecoderDescriptor *hinted = orz_registry_find(extension_hint);
    if (hinted) {
        OrzDecoderHandle *candidate = create_with_descriptor(hinted, data, size);
        if (candidate) {
            orz_decoder_destroy(candidate);
            out_result->format_id = hinted->format_id;
            out_result->confidence = 100;
            return ORZ_OK;
        }
    }
    for (uint32_t i = 0; i < orz_registry_count(); ++i) {
        const OrzDecoderDescriptor *entry = orz_registry_at(i);
        if (entry == hinted) continue;
        if (entry->platform_flags & ORZ_PLATFORM_FLAG_NO_PROBE) continue;
        OrzDecoderHandle *candidate = create_with_descriptor(entry, data, size);
        if (candidate) {
            orz_decoder_destroy(candidate);
            out_result->format_id = entry->format_id;
            out_result->confidence = 80;
            return ORZ_OK;
        }
    }
    return ORZ_ERROR_UNSUPPORTED_FORMAT;
}

orz_status orz_decoder_get_stream_info(const OrzDecoderHandle *decoder, orz_stream_info *out_info) {
    if (!decoder || !out_info) return ORZ_ERROR_INVALID_ARGUMENT;
    // The trailing `format_id` was appended in ABI 1.1; older callers declare a
    // smaller struct and must keep working.
    if (out_info->struct_size < (uint32_t)offsetof(orz_stream_info, format_id) ||
        (out_info->abi_version >> 16u) != ORZ_ABI_VERSION_MAJOR)
        return ORZ_ERROR_ABI_MISMATCH;
    uint32_t declared = out_info->struct_size;
    memset(out_info, 0, bounded_size(declared, sizeof(*out_info)));
    out_info->struct_size = declared;
    out_info->abi_version = ORZ_ABI_VERSION;

    const OrzDecoderDescriptor *entry = orz_registry_find(decoder->format);
    out_info->sample_rate = (uint32_t)orz_decoder_get_sample_rate(decoder);
    out_info->channels = (uint32_t)orz_decoder_get_channels(decoder);
    out_info->duration_seconds = orz_decoder_get_duration(decoder);
    int count = orz_decoder_get_subsong_count(decoder);
    out_info->subsong_count = count > 0 ? (uint32_t)count : 1u;
    out_info->capabilities = effective_capabilities(entry);
    if (ORZ_FIELD_FITS(declared, orz_stream_info, format_id))
        out_info->format_id = entry ? entry->format_id : decoder->format;
    return ORZ_OK;
}

orz_status orz_decoder_render_f32(OrzDecoderHandle *decoder, float *output,
                                  uint32_t requested_frames, uint32_t *out_rendered_frames) {
    if (!decoder || !output || !out_rendered_frames || requested_frames == 0u || requested_frames > INT_MAX)
        return ORZ_ERROR_INVALID_ARGUMENT;
    *out_rendered_frames = 0;
    if (atomic_load(&decoder->cancelled)) return ORZ_ERROR_CANCELLED;
    int rendered = orz_decoder_render(decoder, output, (int)requested_frames);
    if (atomic_load(&decoder->cancelled)) return ORZ_ERROR_CANCELLED;
    if (rendered < 0) return ORZ_ERROR_INTERNAL;
    *out_rendered_frames = (uint32_t)rendered;
    decoder->stat_render_calls += 1u;
    decoder->stat_rendered_frames += (uint64_t)rendered;
    if (rendered == 0) {
        decoder->stat_end_of_stream += 1u;
        return ORZ_END_OF_STREAM;
    }
    return ORZ_OK;
}

orz_status orz_decoder_reset(OrzDecoderHandle *decoder) {
    if (!decoder) return ORZ_ERROR_INVALID_ARGUMENT;
    atomic_store(&decoder->cancelled, 0);
    if (decoder->decoder->context_seek_ms && orz_decoder_seek_ms(decoder, 0) == 0) return ORZ_OK;
    if (!decoder->source_data || decoder->source_size < 32u) return ORZ_ERROR_UNSUPPORTED_OPERATION;
    void *replacement = decoder->decoder->create(decoder->format, decoder->source_data,
                                                 (int)decoder->source_size);
    if (!replacement) return ORZ_ERROR_INTERNAL;
    decoder->decoder->context_destroy(decoder->context);
    decoder->context = replacement;
    if (decoder->selected_subsong > 0 && decoder->decoder->context_select_subsong)
        decoder->decoder->context_select_subsong(decoder->context, (int)decoder->selected_subsong);
    return ORZ_OK;
}

// Render-and-discard seek used when the decoder has no native seek. The input
// bytes are still owned by the handle, so the decoder can be re-created.
static orz_status seek_fast_forward(OrzDecoderHandle *decoder, uint64_t target_ms) {
    int sample_rate = orz_decoder_get_sample_rate(decoder);
    int channels = orz_decoder_get_channels(decoder);
    if (sample_rate <= 0) return ORZ_ERROR_INTERNAL;
    if (channels <= 0 || channels > 8) return ORZ_ERROR_INTERNAL;

    orz_status status = orz_decoder_reset(decoder);
    if (status != ORZ_OK) return status;

    uint64_t target_frames = target_ms * (uint64_t)sample_rate / 1000u;
    if (target_frames == 0) return ORZ_OK;

    const uint32_t chunk = 4096;
    float *scratch = (float *)malloc((size_t)chunk * (size_t)channels * sizeof(float));
    if (!scratch) return ORZ_ERROR_OUT_OF_MEMORY;

    uint64_t rendered_total = 0;
    orz_status result = ORZ_OK;
    while (rendered_total < target_frames) {
        if (atomic_load(&decoder->cancelled)) { result = ORZ_ERROR_CANCELLED; break; }
        uint64_t remaining = target_frames - rendered_total;
        uint32_t want = remaining < chunk ? (uint32_t)remaining : chunk;
        uint32_t rendered = 0;
        orz_status step = orz_decoder_render_f32(decoder, scratch, want, &rendered);
        if (step == ORZ_END_OF_STREAM) break;  // clamped at end of stream
        if (step != ORZ_OK) { result = step; break; }
        if (rendered == 0) break;
        rendered_total += rendered;
    }
    free(scratch);
    return result;
}

orz_status orz_decoder_seek(OrzDecoderHandle *decoder, uint64_t position_ms) {
    if (!decoder || position_ms > INT_MAX) return ORZ_ERROR_INVALID_ARGUMENT;
    const OrzDecoderDescriptor *entry = orz_registry_find(decoder->format);
    uint32_t navigation = entry ? entry->capabilities : 0u;
    if (!(navigation & (ORZ_CAP_SEEK | ORZ_CAP_SEEK_FAST_FORWARD)))
        return ORZ_ERROR_UNSUPPORTED_OPERATION;

    uint64_t target = position_ms;
    double duration = orz_decoder_get_duration(decoder);
    if (duration > 0.0) {
        uint64_t max_ms = (uint64_t)(duration * 1000.0);
        if (target > max_ms) target = max_ms;
    }

    decoder->stat_seek_calls += 1u;
    if (decoder->decoder->context_seek_ms && orz_decoder_seek_ms(decoder, (int)target) == 0)
        return ORZ_OK;
    decoder->stat_fast_forward_seeks += 1u;
    return seek_fast_forward(decoder, target);
}

orz_status orz_decoder_select_subsong_v1(OrzDecoderHandle *decoder, uint32_t subsong) {
    if (!decoder || subsong > INT_MAX) return ORZ_ERROR_INVALID_ARGUMENT;
    if (!decoder->decoder->context_select_subsong) return ORZ_ERROR_UNSUPPORTED_OPERATION;
    if (orz_decoder_select_subsong(decoder, (int)subsong) != 0) return ORZ_ERROR_INVALID_ARGUMENT;
    decoder->selected_subsong = subsong;
    decoder->stat_subsong_selects += 1u;
    return ORZ_OK;
}

orz_status orz_get_subsong_info(const OrzDecoderHandle *decoder, uint32_t index,
                                orz_subsong_info *out_info) {
    if (!decoder || !out_info) return ORZ_ERROR_INVALID_ARGUMENT;
    if (!valid_struct(out_info->struct_size, out_info->abi_version, sizeof(*out_info)))
        return ORZ_ERROR_ABI_MISMATCH;

    int count = orz_decoder_get_subsong_count(decoder);
    if (count < 1) count = 1;
    if (index >= (uint32_t)count) return ORZ_ERROR_INVALID_ARGUMENT;

    uint32_t declared = out_info->struct_size;
    memset(out_info, 0, bounded_size(declared, sizeof(*out_info)));
    out_info->struct_size = declared;
    out_info->abi_version = ORZ_ABI_VERSION;
    out_info->index = index;
    out_info->flags = 0u;
    out_info->duration_seconds = index == decoder->selected_subsong
                                     ? orz_decoder_get_duration(decoder)
                                     : -1.0;

    if (decoder->decoder->context_get_subsong_info) {
        int rc = decoder->decoder->context_get_subsong_info(decoder->context, (int)index, out_info);
        if (rc == -2) return ORZ_ERROR_INVALID_ARGUMENT;
        if (rc == 0) {
            // Adapters own the default flag: "song 0" is not necessarily the
            // default for SAP/SC68 disks.
            out_info->struct_size = declared;
            out_info->abi_version = ORZ_ABI_VERSION;
            out_info->index = index;
            return ORZ_OK;
        }
    }
    if (index == 0) out_info->flags |= ORZ_SUBSONG_FLAG_DEFAULT;
    return ORZ_OK;
}

orz_status orz_decoder_get_stats(const OrzDecoderHandle *decoder, orz_decoder_stats *out_stats) {
    if (!decoder || !out_stats) return ORZ_ERROR_INVALID_ARGUMENT;
    if (!valid_struct(out_stats->struct_size, out_stats->abi_version, sizeof(*out_stats)))
        return ORZ_ERROR_ABI_MISMATCH;
    uint32_t declared = out_stats->struct_size;
    memset(out_stats, 0, bounded_size(declared, sizeof(*out_stats)));
    out_stats->struct_size = declared;
    out_stats->abi_version = ORZ_ABI_VERSION;
    out_stats->render_calls = decoder->stat_render_calls;
    out_stats->rendered_frames = decoder->stat_rendered_frames;
    out_stats->seek_calls = decoder->stat_seek_calls;
    out_stats->seek_fast_forward_calls = decoder->stat_fast_forward_seeks;
    out_stats->subsong_selects = decoder->stat_subsong_selects;
    out_stats->end_of_stream_count = decoder->stat_end_of_stream;
    out_stats->input_bytes = decoder->stat_input_bytes;
    return ORZ_OK;
}

orz_status orz_decoder_cancel(OrzDecoderHandle *decoder) {
    if (!decoder) return ORZ_ERROR_INVALID_ARGUMENT;
    atomic_store(&decoder->cancelled, 1);
    return ORZ_OK;
}

void orz_decoder_destroy_v1(OrzDecoderHandle *decoder) { orz_decoder_destroy(decoder); }
