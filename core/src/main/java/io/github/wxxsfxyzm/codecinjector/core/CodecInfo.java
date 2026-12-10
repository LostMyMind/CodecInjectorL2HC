package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecType;

/** A vendor codec the module adds: the stack's codec index, 64-bit codec ID and display name. */
public final class CodecInfo {
    /**
     * Priority used when this codec is written into the framework's codec preference.
     *
     * It must match the priority the native side registers the codec slot with. Writing
     * BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST (1000000) instead makes the stack pick
     * the slot through the offload selection path, and our vendor encoder never receives
     * PCM — the audio then goes out as plain AAC. With the slot's own priority (L2HC:
     * 1200000, see codec-l2hc/src/main/cpp/l2hc_codec.cpp) the stack takes the vendor
     * path we hook, so the L2HC encoder actually runs.
     */
    public static final int PRIORITY_DEFAULT = 0;

    public final int index;
    public final long codecId;
    public final String name;
    /** 0 = use BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST. */
    public final int priority;

    public CodecInfo(int index, long codecId, String name) {
        this(index, codecId, name, PRIORITY_DEFAULT);
    }

    public CodecInfo(int index, long codecId, String name, int priority) {
        this.index = index;
        this.codecId = codecId;
        this.name = name;
        this.priority = priority;
    }

    /** Priority to write into a codec preference for this codec. */
    public int preferencePriority() {
        return priority == PRIORITY_DEFAULT
                ? BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST
                : priority;
    }

    public boolean matches(BluetoothCodecConfig config) {
        BluetoothCodecType type = config == null ? null : config.getExtendedCodecType();
        return type != null && type.getCodecId() == codecId;
    }
}
