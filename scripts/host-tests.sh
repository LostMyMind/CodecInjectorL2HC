#!/usr/bin/env bash
# Builds and runs the native unit tests on the host (clang, ASan/UBSan): the core (codec registry,
# factory, registration, vendor dispatch) and each codec module.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
core="$root/core/src/main/cpp"
ssc="$root/codec-ssc/src/main/cpp"
aeld="$root/codec-aeld/src/main/cpp"
l2hc="$root/codec-l2hc/src/main/cpp"
out="${TMPDIR:-/tmp}/codecinjector-host-tests"
mkdir -p "$out"
flags=(-std=c++20 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fsanitize=address,undefined)
core_sources=("$core"/codec_registry.cpp "$core"/factory.cpp "$core"/registration.cpp
              "$core"/vendor_dispatch.cpp)
ssc_sources=()
for name in ssc_frame ssc_bitrate ssc_packet ssc_interface ssc_negotiation ssc_codec_state ssc_codec_table; do
    ssc_sources+=("$ssc/$name.cpp")
done
aeld_sources=()
for name in aeld_codec_info aeld_codec_state aeld_packet aeld_source; do
    aeld_sources+=("$aeld/$name.cpp")
done
failed=0
run() {
    local test="$1"; shift
    local name; name="$(basename "$test" .cpp)"
    clang++ "${flags[@]}" "$@" "$test" -o "$out/$name"
    if "$out/$name"; then echo "PASS $name"; else echo "FAIL $name"; failed=1; fi
}
for test in "$root"/core/src/test/cpp/*_test.cpp; do
    run "$test" -I"$core" "${core_sources[@]}"
done
for test in "$root"/codec-ssc/src/test/cpp/*_test.cpp; do
    run "$test" -I"$core" -I"$ssc" "${core_sources[@]}" "${ssc_sources[@]}"
done
# Open SSC encoder/decoder (C): libopus CELT built with the SSC format changes.
opus="$root/third_party/opus"
open_dir="$ssc/open"
clang -std=c11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=shift \
    -DOPUS_BUILD -DCUSTOM_MODES -DVAR_ARRAYS -DHAVE_LRINTF -DSSC_FORMAT \
    -I"$opus/include" -I"$opus/celt" -I"$open_dir" "$opus"/celt/*.c "$open_dir"/*.c \
    "$root/codec-ssc/src/test/cpp/ssc_open_test.c" -lm -o "$out/ssc_open_test"
# libopus CELT 的 mode/cache 是进程级单例（ssc_format.c::ssc_mode 用 static 缓存），
# 设计上活到进程退出，LeakSanitizer 会把它们记成 "still reachable / direct leak"。
# 这是开源 CELT 的既有语义，不是本项目的泄漏；只对这一个 C 测试关掉 leak 检测，
# 其它测试与 ASan/UBSan 的越界/UB 检查照常开启。
if ASAN_OPTIONS=detect_leaks=0 "$out/ssc_open_test" >/dev/null; then echo "PASS ssc_open_test"; else echo "FAIL ssc_open_test"; failed=1; fi
for test in "$root"/codec-aeld/src/test/cpp/*_test.cpp; do
    run "$test" -I"$core" -I"$aeld" "${core_sources[@]}" "${aeld_sources[@]}"
done
# L2HC 线上数据：codec 信息与 Hiecho/Echo1 帧都是纯的、
# 不依赖 Android 的模块，所以能在主机上编译运行，无需栈源码。
# Hiecho 的应答规则（l2c_echo_rsp）也只依赖协议层与会话状态，一并纳入。
for test in "$root"/codec-l2hc/src/test/cpp/*_test.cpp; do
    # l2hc_packet.cpp 只需要 core 的 a2dp_types.h（header-only），
    # 加进来给封包层的分片重试 / 时间戳提交测试用。
    run "$test" -I"$l2hc" -I"$core" "$l2hc/l2hc_codec_info.cpp" "$l2hc/l2hc_packet.cpp" \
        "$l2hc/l2c_echo_protocol.cpp" "$l2hc/l2c_echo_state.cpp" "$l2hc/l2c_echo_rsp.cpp"
done
exit "$failed"
