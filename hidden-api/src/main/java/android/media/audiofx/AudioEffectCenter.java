package android.media.audiofx;

import android.content.Context;

/**
 * HyperOS' sound effect center (miui-framework, on the boot class path), which Settings, MiSound
 * and the Security app use to choose the effect for the current route. Compile-time declaration
 * only; the framework's class is used at runtime.
 * <p>
 * Effects: "dolby", "misound", "none" (original sound), "surround", "spatial". Note that
 * setEffectActive("dolby", false) falls back to MiSound (or none), and ("misound", false) selects
 * Dolby: the two are each other's opposite; ("none", any) deactivates every effect.
 */
public class AudioEffectCenter {
    private AudioEffectCenter() {
        throw new RuntimeException("Stub!");
    }

    public static AudioEffectCenter getInstance(Context context) {
        throw new RuntimeException("Stub!");
    }

    public String getActiveEffect() {
        throw new RuntimeException("Stub!");
    }

    public void setEffectActive(String effect, boolean active) {
        throw new RuntimeException("Stub!");
    }

    public boolean isEffectAvailable(String effect) {
        throw new RuntimeException("Stub!");
    }
}
