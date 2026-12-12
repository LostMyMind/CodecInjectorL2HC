// 作者：LostMyMind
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
 * 开发者选项里的「L2HC 播放质量」，与其它 codec 的质量项并列。选择通过广播
 * 传到蓝牙进程，只改编码器码率；绝不重协商 codec。与其它 codec 的设置一样，
 * 每次连接都恢复为自适应。
 */
final class L2hcSettingsQualityBridge {
    static final String ACTION_SET = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_SET";
    static final String ACTION_QUERY = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_QUERY";
    static final String ACTION_STATE = "io.github.wxxsfxyzm.codecinjector.action.L2HC_QUALITY_STATE";
    static final String EXTRA_MODE = "mode";
    // 蓝牙进程协商出的码率阶梯（kbps，从高到低），用于显示每个档位的真实值。
    static final String EXTRA_LADDER = "ladder";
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
    // 从蓝牙进程收到的实时码率阶梯（kbps，从高到低）；为空时只显示文案。
    private static int[] ladder = new int[0];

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
        // SSC 质量桥先安装（features 列表里 SscFeature 在 L2hcFeature 之前），
        // 且用 postDelayed(0)。把首次尝试延后一个 loop 轮次，让 SSC 先
        // 找到锚点并算好 order；随后在下方读取它的 order。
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

        // 原作者的 SSC 桥用 setOrder(i*2) 重排整个 category，并把自身放在
        // ldacIndex*2+1。照搬到这里会让两个桥争用同一个 order 空间：
        // 后执行的会覆盖对方的 order，把 L2HC 顶到顶部。改为以 SSC 项
        // 已算好的 order 为锚点，紧跟其后。我们从不改动任何兄弟项的 order。
        // SSC 先插入（见 schedule 的延时）。
        Object ssc = find.invoke(screen, SSC_KEY);
        Object ldac = find.invoke(screen, LDAC_KEY);
        Object group = find.invoke(screen, CATEGORY_KEY);
        if (ldac == null || group == null) throw new IllegalStateException("anchor_missing");
        // Prefer SSC's order as the anchor; fall back to LDAC if SSC is not attached yet.
        Object anchor = ssc != null ? ssc : ldac;
        int order = ((Number) anchor.getClass().getMethod("getOrder").invoke(anchor)).intValue() + 1;

        if (existing != null) {
            // 旧版本可能把我们留在顶部并留下过期 order。每次页面重建都
            // 重新锚定，让 OTA 升级后的位置自愈。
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
                .invoke(created, (Object) new CharSequence[] {"0", "1", "2", "3", "4"});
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
                int[] received = intent.getIntArrayExtra(EXTRA_LADDER);
                if (received != null) ladder = received;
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
        // 文案与 l2hc_interface.cpp::bitrate_for_mode() 保持同步。
        //
        // 档位对应*协商到的码率掩码里的第 N 档*，真实 kbps 随耳机变化。
        // 蓝牙进程把协商出的阶梯广播过来（EXTRA_LADDER，从高到低），这里
        // 给每个档位附上真实值；还没起流时阶梯为空，只显示文案。
        // 档位 0 自适应从最高档起步，遇 ACL 拥塞降档，长时间干净后恢复。
        final String[] labels = {
                "自适应比特率",
                "偏重音频质量",
                "偏重音频质量",
                "兼顾音频和连接质量",
                "偏重连接质量",
        };
        CharSequence[] out = new CharSequence[labels.length];
        for (int i = 0; i < labels.length; ++i) {
            // mode 0 起点是最高档（ladder[0]）；mode N 取 ladder[N-1]。
            int tier = (i == 0) ? 0 : (i - 1);
            String suffix = "";
            if (tier < ladder.length) {
                suffix = "（" + ladder[tier] + " kbps）";
            }
            if (i == 0) {
                out[i] = "尽可能提供更佳音质（" +
                        (suffix.isEmpty() ? "自适应比特率" : "自适应 " + ladder[0] + " kbps") + "）";
            } else {
                out[i] = labels[i] + suffix;
            }
        }
        return out;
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
