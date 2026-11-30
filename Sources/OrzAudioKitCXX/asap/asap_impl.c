#include <asap.h>
#include <stdlib.h>
#include <string.h>
#include "audio_engine.h"

#define ASAP_SAMPLE_RATE 44100

typedef struct {
    ASAP *asap;
    short *render_buf;
    int render_buf_size;
    int total_duration_ms;
    int source_channels;
    int songs;
    int default_song;
} ASAPContext;

static void context_destroy(void *opaque);

static void *context_create(const char *format, const unsigned char *data, int len) {
    (void)format;
    ASAPContext *ctx = (ASAPContext *)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->source_channels = 2;
    ctx->asap = ASAP_New();
    if (!ctx->asap) { context_destroy(ctx); return NULL; }

    ASAP_SetSampleRate(ctx->asap, ASAP_SAMPLE_RATE);
    ASAP_DetectSilence(ctx->asap, 5); // 5秒静音自动停止

    // ASAP_Load 参数: (self, filename, module, moduleLen)
    if (!ASAP_Load(ctx->asap, "song.sap", (const unsigned char*)data, len)) {
        context_destroy(ctx); return NULL;
    }

    // 获取时长
    const ASAPInfo *info = ASAP_GetInfo(ctx->asap);
    if (info) {
        ctx->total_duration_ms = ASAPInfo_GetDuration(info, 0);
        ctx->source_channels = ASAPInfo_GetChannels(info);
        ctx->songs = ASAPInfo_GetSongs(info);
        ctx->default_song = ASAPInfo_GetDefaultSong(info);
    }
    if (ctx->songs < 1) ctx->songs = 1;
    if (ctx->default_song < 0 || ctx->default_song >= ctx->songs) ctx->default_song = 0;
    if (ctx->source_channels != 1 && ctx->source_channels != 2) ctx->source_channels = 2;
    if (ctx->total_duration_ms <= 0) ctx->total_duration_ms = 120000;

    // 开始播放
    if (!ASAP_PlaySong(ctx->asap, 0, ctx->total_duration_ms)) {
        context_destroy(ctx); return NULL;
    }

    return ctx;
}

static double context_get_duration(void *opaque) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    return ctx && ctx->asap ? ctx->total_duration_ms / 1000.0 : 0;
}

static int context_get_sample_rate(void *opaque) { (void)opaque;
    return ASAP_SAMPLE_RATE;
}

static int context_get_channels(void *opaque) { (void)opaque;
    return 2; // ASAP 默认输出立体声（POKEY 双声道）
}

static int context_render(void *opaque, float *out, int frames) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    if (!ctx || !ctx->asap) return 0;

    int byte_count = frames * ctx->source_channels * sizeof(short);
    if (!ctx->render_buf || byte_count > ctx->render_buf_size) {
        short *nb = (short *)realloc(ctx->render_buf, (size_t)byte_count);
        if (!nb) return 0;
        ctx->render_buf = nb;
        ctx->render_buf_size = byte_count;
    }

    int generated = ASAP_Generate(ctx->asap, (unsigned char*)ctx->render_buf, byte_count,
                                   ASAPSampleFormat_S16_L_E);
    int samples = generated / sizeof(short);
    int rendered_frames = samples / ctx->source_channels;

    if (ctx->source_channels == 1) {
        for (int i = 0; i < rendered_frames; i++) {
            float sample = ctx->render_buf[i] / 32768.0f;
            out[i * 2] = sample;
            out[i * 2 + 1] = sample;
        }
    } else {
        for (int i = 0; i < rendered_frames * 2; i++) {
            out[i] = ctx->render_buf[i] / 32768.0f;
        }
    }
    return rendered_frames;
}

// ── subsong / seek ──

static int context_get_subsong_count(void *opaque) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    return ctx && ctx->asap ? ctx->songs : -1;
}

static int context_select_subsong(void *opaque, int subsong) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    if (!ctx || !ctx->asap || subsong < 0 || subsong >= ctx->songs) return -1;
    const ASAPInfo *info = ASAP_GetInfo(ctx->asap);
    int duration = info ? ASAPInfo_GetDuration(info, subsong) : -1;
    if (duration <= 0) duration = 120000;
    if (!ASAP_PlaySong(ctx->asap, subsong, duration)) return -1;
    ctx->total_duration_ms = duration;
    return 0;
}

// ASAP keeps its own absolute playback position, so seeking is instant.
static int context_seek_ms(void *opaque, int position_ms) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    if (!ctx || !ctx->asap || position_ms < 0) return -1;
    return ASAP_Seek(ctx->asap, position_ms) ? 0 : -1;
}

static int context_get_subsong_info(void *opaque, int index, orz_subsong_info *out) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    if (!ctx || !ctx->asap || !out) return -1;
    if (index < 0 || index >= ctx->songs) return -2;
    const ASAPInfo *info = ASAP_GetInfo(ctx->asap);
    if (!info) return -1;
    int duration = ASAPInfo_GetDuration(info, index);
    out->duration_seconds = duration > 0 ? (double)duration / 1000.0 : -1.0;
    out->title = ASAPInfo_GetTitleOrFilename(info);
    if (index == ctx->default_song) out->flags |= ORZ_SUBSONG_FLAG_DEFAULT;
    return 0;
}

static void context_destroy(void *opaque) {
    ASAPContext *ctx = (ASAPContext *)opaque;
    if (!ctx) return;
    if (ctx->asap) ASAP_Delete(ctx->asap);
    free(ctx->render_buf);
    free(ctx);
}

static ASAPContext *legacy;
static int impl_load(const unsigned char *data, int len) { context_destroy(legacy); legacy = context_create(NULL, data, len); return legacy != NULL; }
static double impl_get_duration(void) { return context_get_duration(legacy); }
static int impl_get_sample_rate(void) { return context_get_sample_rate(legacy); }
static int impl_get_channels(void) { return context_get_channels(legacy); }
static int impl_render(float *out, int frames) { return context_render(legacy, out, frames); }
static void impl_destroy(void) { context_destroy(legacy); legacy = NULL; }

// ── 导出 Decoder 实例 ──
const Decoder decoder_asap = {
    "asap",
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
