// 作者：LostMyMind
#pragma once

#include "a2dp_types.h"

namespace l2hc {

port::CodecTable make_codec_table(void (*destroy)(void*), void (*delete_object)(void*));

}  // namespace l2hc
