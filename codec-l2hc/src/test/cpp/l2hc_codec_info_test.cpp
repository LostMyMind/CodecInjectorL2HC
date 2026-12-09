// 作者：LostMyMind
// L2HC codec 信息元素的主机测试。参考字节抓自
// FreeClip 2 的 SEP / SET_CONFIGURATION（G:/L2HC/work/recon/*.md）。

#include "l2hc_codec_info.h"

#include <cassert>
#include <cstring>

using namespace l2hc;

int main() {
    // 耳机通告的 peer capability：标记在偏移 2、vendor
    // 0x027d、codec 0x4c37、24-bit、单热 rate 掩码 0x14（48|96）。
    const uint8_t kPeer[12] = {0x0c, 0x00, 0xff, 0x7d, 0x02, 0x00,
                               0x00, 0x37, 0x4c, 0x02, 0x14, 0x60};
    assert(is_l2hc(kPeer));
    Info parsed;
    assert(parse(kPeer, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && parsed.rate_mask == 0x14);
    assert(supports_profile(kPeer));

    // 由对方构造的配置：48 kHz 和大端 0x0160，与本副耳机有声
    // SET_CONFIGURATION 抓包一致。
    uint8_t config[kInfoSize];
    assert(make_config(kPeer, config, false));
    const int off = 0;  // serialize 写裸 12 字节块（标记在 0）
    assert(config[off + 0] == kVendorType);
    assert(config[off + 8] == kRate48kMask);
    assert(config[off + 9] == 0x01 && config[off + 10] == 0x60);

    // 交给栈当作 SET_CONFIGURATION 的块必须完全一致。
    uint8_t cie[kInfoSize];
    make_config_cie(cie);
    assert(memcmp(cie, config, kInfoSize) == 0);

    // 本地 capability 的标记在 0；两种形状都必须能识别。
    uint8_t capability[kInfoSize];
    make_capability(capability);
    assert(capability[0] == kVendorType);
    assert(is_l2hc(capability));

    // 拒绝别的 vendor 的 codec id。
    uint8_t other[12];
    memcpy(other, kPeer, sizeof(other));
    other[5] = 0x00;  // codec id 低字节不再是 0x4c37
    other[6] = 0x00;
    assert(!is_l2hc(other));

    return 0;
}
