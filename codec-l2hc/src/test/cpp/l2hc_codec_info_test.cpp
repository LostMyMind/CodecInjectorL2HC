// 作者：LostMyMind
// L2HC codec 信息元素的主机测试。参考字节抓自
// FreeClip 2 的 SEP / SET_CONFIGURATION（G:/L2HC/work/recon/*.md）。

#include "l2hc_codec_info.h"

#include <cassert>
#include <cstring>

using namespace l2hc;

int main() {
    // 耳机通告的 peer capability：15 字节，标记在偏移 2、
    // vendor 0x027d、codec 0x4c37、24-bit、rate 0x14（48|96）、
    // 大端 bitrate 掩码 0x0160（320|192|144）。
    // 之前 12 字节的夹具把 bitrate 高字节读越界，这里换成抓包得到的真实长度。
    const uint8_t kPeer[15] = {0x0c, 0x00, 0xff, 0x7d, 0x02, 0x00, 0x00,
                               0x37, 0x4c, 0x02, 0x14, 0x01, 0x60, 0x08, 0x00};
    assert(is_l2hc(kPeer));
    Info parsed;
    assert(parse(kPeer, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && parsed.rate_mask == 0x14 &&
           parsed.bitrate == 0x0160);
    assert(supports_profile(kPeer));

    // 无显式请求时取对方声明的最高档（0x14 含 96k 位 → 0x10）；
    // 码率宣告必须与对方 CIE 掩码一致，否则对方按错误档解码。
    uint8_t config[kInfoSize];
    assert(make_config(kPeer, config, false));
    assert(config[8] == kRate96kMask);
    assert(config[9] == 0x01 && config[10] == 0x60);

    // 显式 48 kHz 请求只选 48k（前提：耳机声明了该位）。
    assert(make_config_for_rate(kPeer, config, 48000));
    assert(config[8] == kRate48kMask);
    assert(config[9] == 0x01 && config[10] == 0x60);

    // 本地 capability 的标记在 0；两种形状都必须能识别。
    uint8_t capability[kInfoSize];
    make_capability(capability);
    assert(capability[0] == kVendorType);
    assert(is_l2hc(capability));

    // 反例破坏位深码（off+7）与 rate 掩码（off+8），
    // 旧夹具改的索引 5/6 落在 vendor id 里，是被忽略的空操作。
    uint8_t bad[15];
    memcpy(bad, kPeer, sizeof(bad));
    bad[9] = 0x03;  // 非 24-bit
    assert(!supports_profile(bad));
    memcpy(bad, kPeer, sizeof(bad));
    bad[10] = 0x01;  // 32 kHz，编码器不支持
    assert(!supports_profile(bad));
    memcpy(bad, kPeer, sizeof(bad));
    bad[7] = 0x00;  // codec id 不再是 0x4c37
    assert(!is_l2hc(bad));

    return 0;
}
