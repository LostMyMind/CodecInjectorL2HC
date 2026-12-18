# Huawei L2HC codec plugin. The Huawei encoder ABI and the Hiecho handshake are
# self-contained; the only stack services used are the core's symbol resolver
# and hook helpers (no changes to the core's own hooks).
add_library(codec_l2hc STATIC
    l2hc_codec.cpp
    l2hc_codec_info.cpp
    l2hc_codec_state.cpp
    l2hc_codec_table.cpp
    l2hc_vendor.cpp
    l2hc_interface.cpp
    l2hc_packet.cpp
    l2c_echo_protocol.cpp
    l2c_echo_state.cpp
    l2c_echo_rsp.cpp
    l2c_echo_hook.cpp
    l2c_sdp_forge.cpp
    l2hc_spatial.cpp
    jni_l2hc.cpp)
target_include_directories(codec_l2hc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(codec_l2hc PRIVATE -Wall -Wextra -Werror -fno-exceptions -fno-rtti
    -fvisibility=hidden -fvisibility-inlines-hidden)
set_target_properties(codec_l2hc PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(codec_l2hc PUBLIC port_core)
