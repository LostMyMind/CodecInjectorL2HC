#pragma once

#include "codec_plugin.h"

namespace l2hc {

// Huawei L2HC (vendor 0x027D / codec 0x4C37) as a core codec plugin.
const port::CodecPlugin* plugin();

}  // namespace l2hc
