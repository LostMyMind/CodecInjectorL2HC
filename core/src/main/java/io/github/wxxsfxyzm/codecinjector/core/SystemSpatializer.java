package io.github.wxxsfxyzm.codecinjector.core;

import android.media.AudioAttributes;
import android.media.AudioDeviceAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioSystem;

/**
 * Whether the system Spatializer can render to an A2DP device, asked of the audio policy
 * (AudioSystem.canBeSpatialized with that device): true when an output with the SPATIALIZER flag
 * can be routed to it. For CodecInjector's software codecs that is the case only with the
 * spatializer-zn module, which adds such an output to the Bluetooth software HAL module.
 * <p>
 * Unlike Spatializer.isAvailable(), the answer does not depend on the current route or on whether
 * the Spatializer is enabled. Hidden API (declared in :hidden-api), callable from the platform
 * processes the module runs in (Bluetooth, Settings, Security, system server).
 */
public final class SystemSpatializer {
    private SystemSpatializer() {
    }

    public static boolean canRender(String address) {
        if (address == null) return false;
        AudioDeviceAttributes device = new AudioDeviceAttributes(
                AudioDeviceAttributes.ROLE_OUTPUT, AudioDeviceInfo.TYPE_BLUETOOTH_A2DP, address);
        AudioAttributes attributes = new AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA).build();
        // A multichannel format: the Spatializer only takes channel masks it spatializes.
        AudioFormat format = new AudioFormat.Builder()
                .setSampleRate(48000)
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setChannelMask(AudioFormat.CHANNEL_OUT_5POINT1)
                .build();
        return AudioSystem.canBeSpatialized(attributes, format, new AudioDeviceAttributes[] {device});
    }
}
