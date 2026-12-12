#pragma once

#include <stddef.h>
#include <stdint.h>

#include "codec_plugin.h"
#include "dolby_hal_stage.h"

namespace port {

// Module log line (tag CodecInjector, "stage=module event=...").
void info(const char* event, int a, int b);

// The Dolby Spatializer stage, shared by all codecs: started and stopped by a codec's encoder,
// switched and steered from Java.
DolbyHalStage& spatial();

// Called by a codec's encoder init with the PCM rate of the session being set up (before the stack's
// setup_codec), so the audio HAL session is restarted when the rate changes.
void note_encoder_rate(uint32_t rate);

// Sample-rate preference from the developer option, written by the codec's JNI
// nativeSetRate96k(). 48000 or 96000. Read by codec_info routing so the
// advertised config rate always matches the CIE/encoder rate (no 48k/96k split).
void note_preferred_rate(uint32_t rate);
uint32_t preferred_rate();

// 内联 hook 辅助函数，是对 LSPosed 在 native_init 时提供的 hook 函数的薄封装。
// 暴露出来是为了让 codec 的可选子功能（例如华为 Hiecho 握手）能用与核心层
// 相同的机制安装自己的 hook。target -> replacement，蹦床返回到 *backup。
//
using HookFn = int (*)(void*, void*, void**);
using UnhookFn = int (*)(void*);
int add_hook(void* target, void* replacement, void** backup);
int remove_hook(void* target);

}  // namespace port

// Defined by the app: the codecs the module adds, in order.
void port_codecs(const port::CodecPlugin* const** codecs, size_t* count);
