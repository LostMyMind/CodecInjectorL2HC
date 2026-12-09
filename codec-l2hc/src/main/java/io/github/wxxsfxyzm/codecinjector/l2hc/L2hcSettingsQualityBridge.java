package io.github.wxxsfxyzm.codecinjector.l2hc;

import android.app.BroadcastOptions;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecType;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/**
 * "L2HC playback quality" in developer options, next to the other codecs' quality entries. The
 * choice reaches the Bluetooth process by broadcast and only changes the encoder bitrate; it never
 * renegotiates the codec. Like the other codecs' settings it is adaptive again on every connection.
 */
final class L2hcSettingsQualityBridge {
    static final String ACTION_SET = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_SET";
    static final String ACTION_QUERY = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_QUERY";
    static final String ACTION_STATE = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_STATE";
    static final String EXTRA_MODE = "mode";
    private static final String TAG = "CodecInjectorSettings";
    private static final String KEY = "bluetooth_a2dp_l2hc_bitrate_mode";
    private static final String SSC_KEY = "bluetooth_a2dp_ssc_bitrate_mode";
    private static final String LDAC_KEY = "bluetooth_select_a2dp_ldac_playback_quality";
    private static final String CATEGORY_KEY = "debug_networking_category";
    private static final String CODEC_CONTROLLER =
            "com.android.settings.development.BluetoothAudioCodecPreferenceController";
    private static final String CONTROLLER_BASE =
            "com.android.settings.development.AbstractBluetoothA2dpPreferenceController";
    private static final String DROPDOWN =
            "com.android.settingslib.miuisettings.preference.miuix.DropDownPreference";
    private static final long L2HC_CODEC_ID = 0x0000004c37027dffL;

    private static Object preference;
    private static int mode;
    private static boolean l2hc;
    private static boolean receiverRegistered;

    private L2hcSettingsQualityBridge() {
    }

    static void install(XposedInterface xposed, ClassLoader loader) throws ReflectiveOperationException {
        Class<?> controllerClass = Class.forName(CODEC_CONTROLLER, false, loader);
        Class<?> baseClass = Class.forName(CONTROLLER_BASE, false, loader);
        Class<?> screenClass = Class.forName("androidx.preference.PreferenceScreen", false, loader);
        Method display = baseClass.getDeclaredMethod("displayPreference", screenClass);
        Method currentIndex = controllerClass.getDeclaredMethod(
                "getCurrentA2dpSettingIndex", BluetoothCodecConfig.class);
        xposed.hook(display).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    Object result = chain.proceed();
                    if (controllerClass.isInstance(chain.getThisObject())) {
                        schedule(chain.getArg(0), loader, 0);
                    }
                    return result;
                });
        xposed.hook(currentIndex).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    Object result = chain.proceed();
                    BluetoothCodecConfig config = (BluetoothCodecConfig) chain.getArg(0);
                    BluetoothCodecType type = config == null ? null : config.getExtendedCodecType();
                    l2hc = type != null && type.getCodecId() == L2HC_CODEC_ID;
                    refresh();
                    return result;
                });
        Log.w(TAG, "stage=l2hc_settings_quality event=installed");
    }

    private static void schedule(Object screen, ClassLoader loader, int attempt) {
        // The SSC quality bridge installs first (SscFeature precedes L2hcFeature in the feature
        // list) and uses postDelayed(0). Delay our first attempt by one loop turn so SSC has
        // already found its anchor and computed its order; we then read that order below.
        new Handler(Looper.getMainLooper()).postDelayed(() -> {
            try {
                ensure(screen, loader);
            } catch (Throwable error) {
                if (attempt < 5) schedule(screen, loader, attempt + 1);
                else Log.e(TAG, "stage=l2hc_settings_quality event=insert_failed error=" + error);
            }
        }, 50);
    }

    private static void ensure(Object screen, ClassLoader loader) throws ReflectiveOperationException {
        Method find = screen.getClass().getMethod("findPreference", CharSequence.class);
        Object existing = find.invoke(screen, KEY);
        Context context = (Context) screen.getClass().getMethod("getContext").invoke(screen);
        registerReceiver(context);

        // The author's SSC bridge renumbers the whole category with setOrder(i*2) and places
        // itself at ldacIndex*2+1. Copying that here made two bridges fight over the same order
        // space: whoever ran last overwrote the other's order and pushed L2HC to the top.
        // Instead, anchor to the SSC preference's already-computed order and sit right after it.
        // We never touch a sibling's order. SSC is inserted first (see schedule's delay).
        Object ssc = find.invoke(screen, SSC_KEY);
        Object ldac = find.invoke(screen, LDAC_KEY);
        Object group = find.invoke(screen, CATEGORY_KEY);
        if (ldac == null || group == null) throw new IllegalStateException("anchor_missing");
        // Prefer SSC's order as the anchor; fall back to LDAC if SSC is not attached yet.
        Object anchor = ssc != null ? ssc : ldac;
        int order = ((Number) anchor.getClass().getMethod("getOrder").invoke(anchor)).intValue() + 1;

        if (existing != null) {
            // An older build may have left us at the top with a stale order. Re-anchor every
            // time the screen is rebuilt so the position self-heals after an OTA install.
            existing.getClass().getMethod("setOrder", int.class).invoke(existing, order);
            bind(existing, loader);
            return;
        }
        Class<?> dropdown = Class.forName(DROPDOWN, false, loader);
        Object created = dropdown.getConstructor(Context.class).newInstance(context);
        Class<?> c = created.getClass();
        c.getMethod("setKey", String.class).invoke(created, KEY);
        c.getMethod("setTitle", CharSequence.class).invoke(created, "蓝牙音频 L2HC 编解码器：播放质量");
        c.getMethod("setPersistent", boolean.class).invoke(created, false);
        c.getMethod("setEntryValues", CharSequence[].class)
                .invoke(created, (Object) new CharSequence[] {"0", "1", "2", "3"});
        Class<?> preferenceClass = Class.forName("androidx.preference.Preference", false, loader);
        group.getClass().getMethod("addPreference", preferenceClass).invoke(group, created);
        c.getMethod("setOrder", int.class).invoke(created, order);
        bind(created, loader);
        Log.w(TAG, "stage=l2hc_settings_quality event=inserted order=" + order);
    }

    private static void bind(Object target, ClassLoader loader) throws ReflectiveOperationException {
        Class<?> listenerClass = Class.forName(
                "androidx.preference.Preference$OnPreferenceChangeListener", false, loader);
        Object listener = Proxy.newProxyInstance(loader, new Class<?>[] {listenerClass},
                (proxy, method, args) -> {
                    switch (method.getName()) {
                        case "onPreferenceChange":
                            if (!l2hc) return false;
                            int selected = Integer.parseInt(String.valueOf(args[1]));
                            send(target, new Intent(ACTION_SET).putExtra(EXTRA_MODE, selected));
                            mode = selected;
                            refresh();
                            return true;
                        case "hashCode":
                            return System.identityHashCode(proxy);
                        case "equals":
                            return proxy == args[0];
                        case "toString":
                            return "L2hcQualityListener";
                        default:
                            return null;
                    }
                });
        target.getClass().getMethod("setOnPreferenceChangeListener", listenerClass)
                .invoke(target, listener);
        preference = target;
        refresh();
        send(target, new Intent(ACTION_QUERY));
    }

    private static void registerReceiver(Context context) {
        if (receiverRegistered) return;
        receiverRegistered = true;
        context.getApplicationContext().registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (!"com.android.bluetooth".equals(getSentFromPackage())) return;
                mode = intent.getIntExtra(EXTRA_MODE, 0);
                refresh();
            }
        }, new IntentFilter(ACTION_STATE), null, new Handler(Looper.getMainLooper()),
                Context.RECEIVER_EXPORTED);
    }

    private static void send(Object target, Intent intent) throws ReflectiveOperationException {
        Context context = (Context) target.getClass().getMethod("getContext").invoke(target);
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        context.sendBroadcast(intent.setPackage("com.android.bluetooth"), null, options.toBundle());
    }

    private static CharSequence[] entries() {
        // Keep labels in sync with l2hc_interface.cpp::bitrate_for_mode(). Wording follows the
        // stock LDAC playback-quality entry (自适应比特率 / 偏重音频质量 / 兼顾 / 偏重连接).
        // Ladder is 640/320/192 kbps; mode 0 is a real adaptive bitrate that starts at the top
        // rung and steps down on ACL congestion, recovering after a long clean stretch.
        return new CharSequence[] {
                "尽可能提供更佳音质（自适应比特率）",
                "偏重音频质量（640kbps）",
                "兼顾音频和连接质量（320kbps）",
                "偏重连接质量（192kbps）",
        };
    }

    private static void refresh() {
        Object target = preference;
        if (target == null) return;
        try {
            Class<?> c = target.getClass();
            CharSequence[] entries = entries();
            c.getMethod("setEntries", CharSequence[].class).invoke(target, (Object) entries);
            c.getMethod("setEnabled", boolean.class).invoke(target, l2hc);
            c.getMethod("setValue", String.class).invoke(target, Integer.toString(mode));
            c.getMethod("setSummary", CharSequence.class)
                    .invoke(target, l2hc ? entries[mode] : "仅在使用 L2HC 时可用");
        } catch (ReflectiveOperationException error) {
            Log.e(TAG, "stage=l2hc_settings_quality event=refresh_failed error=" + error);
        }
    }
}
