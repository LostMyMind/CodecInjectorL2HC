package io.github.wxxsfxyzm.codecinjector.l2hc;

/** The L2HC codec plugin's native controls (in the module's native library). */
final class L2hcNative {
    private L2hcNative() {
    }

    /** Bitrate mode: 0 adaptive, 1/2/3 fixed 960/640/320 kbps. Takes effect on reconnect. */
    static native void nativeSetQualityMode(int mode);

    /** Enables the Echo1 audio-SDP handshake that makes the earbud offer L2HC. */
    static native void nativeSetEchoEnabled(boolean enabled);
}
