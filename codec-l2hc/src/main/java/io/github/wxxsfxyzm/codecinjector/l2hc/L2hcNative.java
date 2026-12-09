// 作者：LostMyMind
package io.github.wxxsfxyzm.codecinjector.l2hc;

/** L2HC codec 插件的 native 控制接口（在模块的 native library 里）。 */
final class L2hcNative {
    private L2hcNative() {
    }

    /** 码率档位：0 自适应（640/320/192），1/2/3 固定 640/320/192 kbps。 */
    static native void nativeSetQualityMode(int mode);

    /** 启用让耳机通告 L2HC 的 Echo1 audio-SDP 握手。 */
    static native void nativeSetEchoEnabled(boolean enabled);

    /**
     * 兜底采样率偏好：框架无显式请求速率时用 96 kHz。
     * 框架每连接的请求（开发者选项「蓝牙音频采样率」）写进 codec 对象，且始终
     * 优先于本值。
     * 仿照原作者的 SSC nativeSetUhq。
     */
    static native void nativeSetRate96k(boolean preferred);
}
