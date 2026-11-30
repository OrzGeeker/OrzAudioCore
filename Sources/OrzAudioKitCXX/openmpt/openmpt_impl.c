#include <libopenmpt/libopenmpt.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "audio_engine.h"

// C++ 异常安全包装（在 cxx_helpers.cpp 中实现）
extern openmpt_module* safe_openmpt_create(const unsigned char* data, size_t len);
extern double safe_openmpt_duration(openmpt_module* mod);
extern size_t safe_openmpt_render_interleaved(openmpt_module* mod, int rate,
                                              size_t frames, float* out);
extern void safe_openmpt_destroy(openmpt_module* mod);
extern int safe_openmpt_subsong_info(openmpt_module* mod, int index,
                                     char* title, size_t capacity, double* duration);

// ── 旧 ABI 兼容状态；实例 API 不使用它 ──
static openmpt_module *mod = NULL;

// Per-handle state. The module itself stays a plain pointer; `title` is scratch
// for orz_subsong_info.title (valid until the next call on this handle).
typedef struct {
    openmpt_module *module;
    char title[256];
} OpenMPTContext;

// ── Decoder 接口实现 ──

static int impl_load(const unsigned char *data, int len) {
    if (mod) {
        safe_openmpt_destroy(mod);
        mod = NULL;
    }
    mod = safe_openmpt_create(data, (size_t)len);
    return mod ? 1 : 0;
}

static double impl_get_duration() {
    if (!mod) return 0;
    return safe_openmpt_duration(mod);
}

static int impl_get_sample_rate() {
    return 48000;
}

static int impl_get_channels() {
    return 2;
}

static int impl_render(float *out, int frames) {
    if (!mod) return 0;

    return (int)safe_openmpt_render_interleaved(
        mod, 48000, (size_t)frames, out
    );
}

static void impl_destroy() {
    if (mod) {
        safe_openmpt_destroy(mod);
        mod = NULL;
    }
}

static void *context_create(const char *format, const unsigned char *data, int len) {
    (void)format;
    openmpt_module *created = safe_openmpt_create(data, (size_t)len);
    if (!created) return NULL;
    OpenMPTContext *ctx = (OpenMPTContext *)calloc(1, sizeof(*ctx));
    if (!ctx) { safe_openmpt_destroy(created); return NULL; }
    ctx->module = created;
    return ctx;
}

static double context_get_duration(void *context) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    return ctx && ctx->module ? safe_openmpt_duration(ctx->module) : 0.0;
}

static int context_get_sample_rate(void *context) { (void)context; return 48000; }
static int context_get_channels(void *context) { (void)context; return 2; }

static int context_render(void *context, float *out, int frames) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    if (!ctx || !ctx->module || !out || frames <= 0) return 0;
    return (int)safe_openmpt_render_interleaved(ctx->module, 48000, (size_t)frames, out);
}

static void context_destroy(void *context) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    if (!ctx) return;
    if (ctx->module) safe_openmpt_destroy(ctx->module);
    free(ctx);
}

static int context_get_subsong_count(void *context) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    return ctx && ctx->module ? (int)openmpt_module_get_num_subsongs(ctx->module) : -1;
}

static int context_select_subsong(void *context, int subsong) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    if (!ctx || !ctx->module || subsong < 0) return -1;
    if (subsong >= context_get_subsong_count(context)) return -1;
    return openmpt_module_select_subsong(ctx->module, subsong) ? 0 : -1;
}

static int context_seek_ms(void *context, int position_ms) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    if (!ctx || !ctx->module || position_ms < 0) return -1;
    return openmpt_module_set_position_seconds(ctx->module, position_ms / 1000.0) >= 0 ? 0 : -1;
}

static int context_get_subsong_info(void *context, int index, orz_subsong_info *out) {
    OpenMPTContext *ctx = (OpenMPTContext *)context;
    if (!ctx || !ctx->module || !out) return -1;
    ctx->title[0] = '\0';
    out->title = ctx->title;
    out->duration_seconds = -1.0;
    if (index == 0) out->flags |= ORZ_SUBSONG_FLAG_DEFAULT;
    return safe_openmpt_subsong_info(ctx->module, index, ctx->title, sizeof(ctx->title),
                                     &out->duration_seconds);
}

// ── 导出 Decoder 实例 ──
const Decoder decoder_openmpt = {
    "libopenmpt",
    impl_load,
    impl_get_duration,
    impl_get_sample_rate,
    impl_get_channels,
    impl_render,
    impl_destroy,
    context_create,
    context_get_duration,
    context_get_sample_rate,
    context_get_channels,
    context_render,
    context_destroy,
    context_get_subsong_count,
    context_select_subsong,
    context_seek_ms,
    context_get_subsong_info
};
