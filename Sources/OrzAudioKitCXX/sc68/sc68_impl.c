/**
 * sc68 decoder wrapper — Atari ST (YM) / Amiga formats
 *
 * Uses api68 API with inline replay data.
 * Output: 44100Hz stereo interleaved float32 PCM.
 */
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>
#include "audio_engine.h"
#ifndef EMSCRIPTEN
#define EMSCRIPTEN 1  // 暴露 api68_override_max_playtime 等 EMSCRIPTEN 专用函数
#endif
#include "api68/api68.h"

// ── 每个公开 handle 的物化 PCM 状态 ──
//
// libsc68/emu68 内部是单例状态，所以这里在拿锁时把整段输出物化成 PCM，
// 之后所有 render/seek 都是纯内存操作（也因此 seek 是 O(1)）。
typedef struct {
    api68_t *sc68;
    int sample_rate;
    int duration_ms;
    int sc68_ended;
    int rendered_frames;
    int max_render_frames;
    int *decoded_pcm;
    // Input bytes stay valid for the handle lifetime (owned copy or mmap);
    // subsong switching re-materializes from them.
    const unsigned char *source;
    int source_len;
    int track;                 // 0-based subsong index (api68 uses 1-based)
    int track_count;
    int default_track;
    char **titles;             // track_count entries, owned
    unsigned int *track_ms;    // track_count entries, 0 = unknown
    char title_scratch[256];
} SC68Context;

// libsc68/emu68 is internally singleton-based. Materialize its bounded
// three-second output while holding the core, then release it. Live decoder
// handles are fully independent and render concurrently from their own PCM.
static atomic_flag sc68_core_lock = ATOMIC_FLAG_INIT;
static void lock_core(void) { while (atomic_flag_test_and_set_explicit(&sc68_core_lock, memory_order_acquire)) {} }
static void unlock_core(void) { atomic_flag_clear_explicit(&sc68_core_lock, memory_order_release); }

// 适配 Emscripten 的 malloc 签名 (void*(unsigned long) vs void*(unsigned int))
static void *sc68_alloc(unsigned int size) { return malloc((size_t)size); }
static void sc68_free(void *p) { free(p); }

// ── inline replay data 注册 ──
extern void register_players(void);

static void free_metadata(SC68Context *ctx) {
    if (ctx->titles) {
        for (int i = 0; i < ctx->track_count; ++i) free(ctx->titles[i]);
        free(ctx->titles);
        ctx->titles = NULL;
    }
    free(ctx->track_ms);
    ctx->track_ms = NULL;
}

static void capture_metadata(SC68Context *ctx, api68_t *api) {
    int tracks = api68_tracks(api);
    if (tracks < 0) tracks = 0;
    ctx->track_count = tracks > 0 ? tracks : 1;
    ctx->titles = (char **)calloc((size_t)ctx->track_count, sizeof(char *));
    ctx->track_ms = (unsigned int *)calloc((size_t)ctx->track_count, sizeof(unsigned int));
    if (!ctx->titles || !ctx->track_ms) { free_metadata(ctx); ctx->track_count = 1; return; }

    ctx->default_track = 0;
    for (int index = 0; index < ctx->track_count; ++index) {
        api68_music_info_t info;
        memset(&info, 0, sizeof(info));
        if (api68_music_info(api, &info, index + 1, 0) == 0) {
            if (info.title && info.title[0]) {
                size_t len = strlen(info.title);
                ctx->titles[index] = (char *)malloc(len + 1u);
                if (ctx->titles[index]) memcpy(ctx->titles[index], info.title, len + 1u);
            }
            if (info.time_ms > 0 && info.time_ms < 3600000u) ctx->track_ms[index] = info.time_ms;
        }
    }
    // api68_play(api, 0) selects the disk's default track; use it when known.
    int current = api68_play(api, -1);
    if (current > 0 && current <= ctx->track_count) ctx->default_track = current - 1;
}

// Materialize `track` (0-based) into ctx->decoded_pcm. Returns 0 on success.
static int materialize(SC68Context *ctx, int track) {
    lock_core();

    register_players();

    api68_init_t init68;
    memset(&init68, 0, sizeof(init68));
    init68.alloc = sc68_alloc;
    init68.free = sc68_free;
    init68.sampling_rate = ctx->sample_rate;

    api68_t *api = api68_init(&init68);
    if (!api) { unlock_core(); return -1; }

    if (api68_verify_mem((const void *)ctx->source, ctx->source_len) < 0
        || api68_load_mem(api, (const void *)ctx->source, ctx->source_len)) {
        api68_shutdown(api);
        unlock_core();
        return -1;
    }

    if (!ctx->titles) capture_metadata(ctx, api);
    if (track < 0 || track >= ctx->track_count) track = ctx->default_track;

    // Start once so libsc68 associates the replay before music_info().
    api68_play(api, track + 1);

    // 获取时长
    api68_music_info_t info;
    memset(&info, 0, sizeof(info));
    int duration = 0;
    if (api68_music_info(api, &info, track + 1, 0) == 0 && info.time_ms > 0 && info.time_ms < 3600000u) {
        duration = (int)info.time_ms;
    }
    if (duration <= 0 && ctx->track_ms && track < ctx->track_count) {
        duration = (int)ctx->track_ms[track];
    }
    // Unknown/implausible metadata gets the same explicit three-minute policy
    // as SID.
    if (duration <= 0 || duration > 180000) duration = 180000;
    api68_override_max_playtime(duration);

    int max_frames = (int)((int64_t)duration * ctx->sample_rate / 1000);
    int *pcm = (int *)malloc((size_t)max_frames * sizeof(int));
    if (!pcm) {
        api68_shutdown(api);
        unlock_core();
        return -1;
    }
    int decoded = 0;
    while (decoded < max_frames) {
        int count = max_frames - decoded;
        if (count > 512) count = 512;
        int status = api68_process(api, pcm + decoded, count);
        if (status == API68_MIX_ERROR) break;
        decoded += count;
        if (status & API68_END) break;
    }
    api68_stop(api);
    api68_shutdown(api);
    unlock_core();

    if (decoded <= 0) { free(pcm); return -1; }

    free(ctx->decoded_pcm);
    ctx->decoded_pcm = pcm;
    ctx->max_render_frames = decoded;
    ctx->duration_ms = (int)((int64_t)decoded * 1000 / ctx->sample_rate);
    ctx->rendered_frames = 0;
    ctx->sc68_ended = 0;
    ctx->track = track;
    return 0;
}

// ── Decoder 接口实现 ──

static void context_destroy(void *opaque);

static void *context_create(const char *format, const unsigned char *data, int len)
{
    (void)format;
    if (!data || len <= 0) return NULL;
    SC68Context *ctx = (SC68Context *)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->sample_rate = 44100;
    ctx->source = data;
    ctx->source_len = len;
    if (materialize(ctx, 0) != 0) { context_destroy(ctx); return NULL; }
    return ctx;
}

static double context_get_duration(void *opaque)
{
    SC68Context *ctx = (SC68Context *)opaque;
    return ctx ? ctx->duration_ms / 1000.0 : 0;
}

static int context_get_sample_rate(void *opaque)
{
    return opaque ? ((SC68Context *)opaque)->sample_rate : 0;
}

static int context_get_channels(void *opaque)
{
    return opaque ? 2 : 0;
}

static int context_render(void *opaque, float *out, int frames)
{
    SC68Context *ctx = (SC68Context *)opaque;
    if (!ctx || !ctx->decoded_pcm) return 0;

    // 歌曲已结束，返回 0 让 JS 流式循环退出
    if (ctx->sc68_ended) return 0;

    int to_process = frames;

    // 硬限制：最多渲染 duration_ms 对应的帧数
    // 防止 api68 内部 m->frames 覆盖了 max_playtime 设置
    if (ctx->max_render_frames > 0 && ctx->rendered_frames >= ctx->max_render_frames) {
        ctx->sc68_ended = 1;
        return 0;
    }
    int remaining = ctx->max_render_frames > 0
        ? ctx->max_render_frames - ctx->rendered_frames
        : to_process;
    if (to_process > remaining) to_process = remaining;

    for (int i = 0; i < to_process; i++) {
        int v = ctx->decoded_pcm[ctx->rendered_frames + i];
        out[i * 2 + 0] = (float)(int16_t)(v & 0xFFFF) / 32768.0f;
        out[i * 2 + 1] = (float)(int16_t)(v >> 16) / 32768.0f;
    }
    ctx->rendered_frames += to_process;
    return to_process;
}

// ── subsong / seek ──

static int context_get_subsong_count(void *opaque)
{
    SC68Context *ctx = (SC68Context *)opaque;
    return ctx ? (ctx->track_count > 0 ? ctx->track_count : 1) : -1;
}

static int context_select_subsong(void *opaque, int subsong)
{
    SC68Context *ctx = (SC68Context *)opaque;
    if (!ctx || subsong < 0 || subsong >= ctx->track_count) return -1;
    if (subsong == ctx->track) return 0;
    return materialize(ctx, subsong) == 0 ? 0 : -1;
}

// The whole track is materialized, so seeking is an index update.
static int context_seek_ms(void *opaque, int position_ms)
{
    SC68Context *ctx = (SC68Context *)opaque;
    if (!ctx || !ctx->decoded_pcm || position_ms < 0) return -1;
    int64_t frames = (int64_t)position_ms * ctx->sample_rate / 1000;
    if (frames > ctx->max_render_frames) frames = ctx->max_render_frames;
    ctx->rendered_frames = (int)frames;
    ctx->sc68_ended = 0;
    return 0;
}

static int context_get_subsong_info(void *opaque, int index, orz_subsong_info *out)
{
    SC68Context *ctx = (SC68Context *)opaque;
    if (!ctx || !out) return -1;
    if (index < 0 || index >= ctx->track_count) return -2;
    ctx->title_scratch[0] = '\0';
    if (ctx->titles && ctx->titles[index]) {
        strncpy(ctx->title_scratch, ctx->titles[index], sizeof(ctx->title_scratch) - 1u);
        ctx->title_scratch[sizeof(ctx->title_scratch) - 1u] = '\0';
    }
    out->title = ctx->title_scratch;
    out->duration_seconds = ctx->track_ms && ctx->track_ms[index] > 0
                                ? (double)ctx->track_ms[index] / 1000.0
                                : -1.0;
    if (index == ctx->default_track) out->flags |= ORZ_SUBSONG_FLAG_DEFAULT;
    return 0;
}

static void context_destroy(void *opaque)
{
    SC68Context *ctx = (SC68Context *)opaque;
    if (!ctx) return;
    if (ctx->sc68) {
        api68_stop(ctx->sc68);
        api68_shutdown(ctx->sc68);
    }
    free(ctx->decoded_pcm);
    free_metadata(ctx);
    free(ctx);
}

static SC68Context *legacy;
static int impl_load(const unsigned char *data, int len) { context_destroy(legacy); legacy = context_create(NULL, data, len); return legacy != NULL; }
static double impl_get_duration(void) { return context_get_duration(legacy); }
static int impl_get_sample_rate(void) { return context_get_sample_rate(legacy); }
static int impl_get_channels(void) { return context_get_channels(legacy); }
static int impl_render(float *out, int frames) { return context_render(legacy, out, frames); }
static void impl_destroy(void) { context_destroy(legacy); legacy = NULL; }

// ── 导出 Decoder 实例 ──
const Decoder decoder_sc68 = {
    "sc68",
    impl_load,
    impl_get_duration,
    impl_get_sample_rate,
    impl_get_channels,
    impl_render,
    impl_destroy,
    context_create, context_get_duration, context_get_sample_rate,
    context_get_channels, context_render, context_destroy,
    context_get_subsong_count, context_select_subsong, context_seek_ms,
    context_get_subsong_info
};
