package android.media;

/** Hidden framework API (compile-time declaration only; the framework's class is used at runtime). */
public class AudioSystem {
    private AudioSystem() {
        throw new RuntimeException("Stub!");
    }

    /**
     * Whether an output with the SPATIALIZER flag can be routed to these devices for this audio
     * (AudioPolicyManager::canBeSpatialized), independent of whether the Spatializer is enabled.
     */
    public static native boolean canBeSpatialized(AudioAttributes attributes, AudioFormat format,
            AudioDeviceAttributes[] devices);
}
