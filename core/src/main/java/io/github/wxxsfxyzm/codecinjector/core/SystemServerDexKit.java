package io.github.wxxsfxyzm.codecinjector.core;

import android.util.Log;
import java.lang.reflect.Method;
import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.MethodMatcher;
import org.luckypray.dexkit.result.MethodData;
import org.luckypray.dexkit.result.MethodDataList;

/**
 * Shared DexKit access for the system_server hooks.
 *
 * <p>{@code OutputRebuildProbe} used to locate the private AudioDeviceInventory methods by bare
 * {@code getDeclaredMethod} signatures. That breaks if a ROM rebuild renames a method even though
 * its source behaviour is unchanged (the user's {@code aa -> b1} scenario). This helper locates
 * those methods from services.jar by declaring class + return type + parameter types, with no
 * method-name dependency. Exact-signature reflection remains as the fallback in the caller.
 *
 * <p>Only used from {@code onSystemServerStarting()}. Verified on device: libdexkit.so loads in
 * system_server and services.jar scans in ~6 ms. Failures are non-fatal; callers fall back.
 */
final class SystemServerDexKit {
    private static final String TAG = "CodecInjector";
    private static final String SERVICES_JAR = "/system/framework/services.jar";
    private static final String FRAMEWORK_JAR = "/system/framework/framework.jar";

    private static boolean sLoaded;

    private SystemServerDexKit() {}

    static synchronized boolean ensureLoaded() {
        if (sLoaded) return true;
        try {
            System.loadLibrary("dexkit");
            sLoaded = true;
            Log.w(TAG, "stage=dexkit event=so_loaded");
            return true;
        } catch (Throwable error) {
            Log.e(TAG, "stage=dexkit event=so_load_failed error=" + error);
            return false;
        }
    }

    /** Open services.jar once per caller; the caller must close it in a try-with-resources. */
    static DexKitBridge openServices() {
        return open(SERVICES_JAR);
    }

    /** framework.jar holds AudioSystem.setDeviceConnectionState, the A2 gate hook. */
    static DexKitBridge openFramework() {
        return open(FRAMEWORK_JAR);
    }

    private static DexKitBridge open(String path) {
        if (!ensureLoaded()) return null;
        try {
            DexKitBridge bridge = DexKitBridge.create(path);
            if (bridge == null) {
                Log.e(TAG, "stage=dexkit event=bridge_create_failed path=" + path);
            }
            return bridge;
        } catch (Throwable error) {
            Log.e(TAG, "stage=dexkit event=bridge_create_error path=" + path + " error=" + error);
            return null;
        }
    }

    /** Resolve a method by feature match; require exactly one hit so a wrong guess never hooks. */
    static Method findSingle(DexKitBridge bridge, MethodMatcher matcher,
            ClassLoader loader, String target) {
        try {
            MethodDataList found = bridge.findMethod(FindMethod.create().matcher(matcher));
            if (found.size() != 1) {
                Log.w(TAG, "stage=dexkit event=lookup_ambiguous target=" + target
                        + " matches=" + found.size());
                return null;
            }
            MethodData data = found.get(0);
            Method method = data.getMethodInstance(loader);
            try {
                method.setAccessible(true);
            } catch (Throwable ignored) {
                // Keep the method: invoke() may still work for a public framework method.
            }
            Log.w(TAG, "stage=dexkit event=method_found target=" + target
                    + " name=" + data.getMethodName()
                    + " class=" + data.getDeclaredClassName()
                    + " params=" + data.getParamTypeNames()
                    + " ret=" + data.getReturnTypeName());
            return method;
        } catch (Throwable error) {
            Log.e(TAG, "stage=dexkit event=lookup_error target=" + target + " error=" + error);
            return null;
        }
    }
}
