// 作者：LostMyMind
#pragma once

#include "codec_plugin.h"

namespace l2hc {

// 华为 L2HC（vendor 0x027D / codec 0x4C37）作为核心 codec 插件。
const port::CodecPlugin* plugin();

}  // namespace l2hc
