package io.github.wxxsfxyzm.codecinjector.core;

import android.Manifest;
import android.app.ActivityThread;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import io.github.libxposed.api.XposedModule;
import io.github.libxposed.api.XposedModuleInterface;
import java.util.ArrayList;
import java.util.List;

/**
 * Runs the module in each process: installs what every codec needs and hands each codec feature
 * its processes and packages.
 */
public final class PortRuntime {
    public static final String BLUETOOTH = "com.android.bluetooth";
    public static final String SETTINGS = "com.android.settings";
    // This LSPosed fork labels the framework scope "system" (not "system_server") in scope.list;
    // PackageReadyParam.getPackageName() therefore varies ("system" / "system_server" / "android").
    // onModuleLoaded's getProcessName() is the stable "system_server"; reuse it as a fallback.
    private static final String SYSTEM_SERVER = "system_server";
    // Debug controls (adb, needs android.permission.DUMP):
    //   am broadcast -p com.android.bluetooth -a <prefix>.SELECT_CODEC --ei index 18
    //   am broadcast -p com.android.bluetooth -a <prefix>.SPATIAL_ON | SPATIAL_OFF
    private static final String ACTION_PREFIX = "io.github.wxxsfxyzm.codecinjector.action.";
    private static final String SELECT_CODEC = ACTION_PREFIX + "SELECT_CODEC";
    private static final String SPATIAL_ON = ACTION_PREFIX + "SPATIAL_ON";
    private static final String SPATIAL_OFF = ACTION_PREFIX + "SPATIAL_OFF";
    private static final String TAG = "CodecInjector";

    private final XposedModule module;
    private final String nativeLibrary;
    private final List<CodecFeature> features;
    private final List<CodecInfo> codecs = new ArrayList<>();
    private boolean bluetooth;
    private boolean bluetoothLoaded;
    private boolean systemServerProcess;

    public PortRuntime(XposedModule module, String nativeLibrary, List<CodecFeature> features) {
        this.module = module;
        this.nativeLibrary = nativeLibrary;
        this.features = List.copyOf(features);
        for (CodecFeature feature : this.features) codecs.add(feature.codec());
    }

    public void onModuleLoaded(XposedModuleInterface.ModuleLoadedParam param) {
        String process = param.getProcessName();
        bluetooth = BLUETOOTH.equals(process);
        systemServerProcess = SYSTEM_SERVER.equals(process);
        if (bluetooth || SETTINGS.equals(process)) CodecTypes.installCreateFromType(module, codecs);
        if (bluetooth) CodecTypes.installStatusEncoderFormat(module, codecs);
        if (process == null) return;
        for (CodecFeature feature : features) feature.onProcess(module, process);
    }

    /**
     * libxposed routes system_server through this dedicated callback; onPackageReady's
     * isFirstPackage() is NEVER true there (confirmed in libxposed api-102 javadoc), so all
     * framework-side hooks must be installed here. This was the reason the old system_server
     * hook never installed despite correct scope.
     *
     * Active fix in system_server is OutputRebuildProbe (A2 full cycle). The pre-A2
     * AudioBrokerRouteFix is kept for rollback but disabled by its own compile-time switch.
     */
    public void onSystemServerStarting(XposedModuleInterface.SystemServerStartingParam param) {
        Log.w(TAG, "stage=outfix event=system_server_starting");
        AudioBrokerRouteFix.install(module, param.getClassLoader());
        OutputRebuildProbe.install(module, param.getClassLoader());
    }

    public void onPackageReady(XposedModuleInterface.PackageReadyParam param) {
        if (!param.isFirstPackage()) return;
        String name = param.getPackageName();
        if (systemServerProcess || SYSTEM_SERVER.equals(name) || "system".equals(name)) {
            // No-op: system_server hooks are installed in onSystemServerStarting(). Kept as a
            // defensive log in case a fork still routes the framework through onPackageReady.
            Log.w(TAG, "stage=routefix event=system_server_pkg_fallback name=" + name);
            return;
        }
        if (SETTINGS.equals(name)) {
            SettingsCodecBridge.install(module, param.getClassLoader(), codecs);
            for (CodecFeature feature : features) feature.onSettings(module, param.getClassLoader());
            return;
        }
        if (BLUETOOTH.equals(name)) {
            if (bluetooth && !bluetoothLoaded) startBluetooth(param.getClassLoader());
            return;
        }
        for (CodecFeature feature : features) feature.onPackage(module, param);
    }

    private void startBluetooth(ClassLoader loader) {
        bluetoothLoaded = true;
        System.loadLibrary(nativeLibrary);
        Handler handler = new Handler(Looper.getMainLooper());
        handler.post(new Runnable() {
            int attempts;

            @Override public void run() {
                // The Bluetooth application object exists shortly after package load.
                Context context = ActivityThread.currentApplication();
                if (context == null) {
                    if (++attempts < 120) handler.postDelayed(this, 250);
                    else Log.e(TAG, "stage=control context_unavailable");
                    return;
                }
                BluetoothHost host = new BluetoothHost(module, context, handler, loader, codecs);
                registerDebugControls(host);
                java.util.Set<String> poseSources = new java.util.HashSet<>();
                for (CodecFeature feature : features) {
                    feature.onBluetooth(host);
                    poseSources.addAll(feature.poseSources());
                }
                PoseLink.serve(context, handler, (yaw, pitch) -> {
                    NativeBridge.setYaw(yaw);
                    NativeBridge.setPitch(pitch);
                }, poseSources);
                Log.w(TAG, "stage=control registered=1");
            }
        });
    }

    private static void registerDebugControls(BluetoothHost host) {
        IntentFilter filter = new IntentFilter();
        filter.addAction(SELECT_CODEC);
        filter.addAction(SPATIAL_ON);
        filter.addAction(SPATIAL_OFF);
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (intent == null || !BLUETOOTH.equals(intent.getPackage())) return;
                String action = intent.getAction();
                if (SPATIAL_ON.equals(action) || SPATIAL_OFF.equals(action)) {
                    NativeBridge.setSpatial(SPATIAL_ON.equals(action));
                    return;
                }
                try {
                    host.selectCodec(intent.getIntExtra("index", -1));
                } catch (Exception error) {
                    Log.e(TAG, "stage=codec_select error=" + error.getClass().getSimpleName());
                }
            }
        }, filter, Manifest.permission.DUMP, host.handler, Context.RECEIVER_EXPORTED);
    }
}
