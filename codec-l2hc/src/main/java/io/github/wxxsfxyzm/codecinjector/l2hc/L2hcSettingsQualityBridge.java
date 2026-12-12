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
    // 蓝牙进程发来的显示档位表：扁平 [role, kbps, role, kbps, ...]。
    static final String EXTRA_LADDER = "ladder";
    // role 与 native 的 DisplayRole 对齐。
    private static final int ROLE_ADAPTIVE = 0;
    private static final int ROLE_CONNECTION = 1;
    private static final int ROLE_BALANCED = 2;
    private static final int ROLE_QUALITY = 3;
    private static final int ROLE_OVERCLOCK = 4;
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
    // 从蓝牙进程收到的显示档位表：[role, kbps] 对；为空时只显示兜底文案。
    private static int[] displayPairs = new int[0];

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
                if (received != null) displayPairs = received;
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

    private static String roleLabel(int role, int kbps) {
        String name;
        switch (role) {
            case ROLE_CONNECTION: name = "偏重连接质量"; break;
            case ROLE_BALANCED: name = "兼顾音频和连接质量"; break;
            case ROLE_QUALITY: name = "偏重音频质量"; break;
            case ROLE_OVERCLOCK: name = "超频档位"; break;
            case ROLE_ADAPTIVE:
            default:
                return "尽可能提供更佳音质（自适应" +
                        (kbps > 0 ? " " + kbps + " kbps" : "比特率") + "）";
        }
        return name + "（" + kbps + " kbps）";
    }

    private static CharSequence[] entries() {
        // 显示表来自蓝牙进程：[role, kbps] 对，已按码率升序去重。
        // 渲染规则：
        //   耳机声明的最低档=偏重连接质量、最高档=偏重音频质量、中间=兼顾；
        //   声明档只有一档时按连接质量、两档时无「兼顾」；
        //   320/640/960 中耳机未声明的补成「超频档位」——用户选它就真跑该值
        //   （main 已验证 640/960 能打通，960 不稳，风险由用户承担）。
        // 还没起流（表为空）时只显示一个自适应兜底，避免空下拉。
        int pairs = displayPairs.length / 2;
        if (pairs == 0) {
            return new CharSequence[]{"尽可能提供更佳音质（自适应比特率）"};
        }
        CharSequence[] out = new CharSequence[pairs];
        for (int i = 0; i < pairs; ++i) {
            out[i] = roleLabel(displayPairs[i * 2], displayPairs[i * 2 + 1]);
        }
        return out;
    }

    private static void refresh() {
        Object target = preference;
        if (target == null) return;
        try {
            Class<?> c = target.getClass();
            CharSequence[] entries = entries();
            // 档位数随耳机变化，entryValues 必须同步生成 0..N-1；
            // 固定 5 个会让选中值与实际档位错配。
            CharSequence[] values = new CharSequence[entries.length];
            for (int i = 0; i < entries.length; ++i) values[i] = Integer.toString(i);
            c.getMethod("setEntryValues", CharSequence[].class).invoke(target, (Object) values);
            c.getMethod("setEntries", CharSequence[].class).invoke(target, (Object) entries);
            c.getMethod("setEnabled", boolean.class).invoke(target, l2hc);
            int safeMode = mode >= 0 && mode < entries.length ? mode : 0;
            c.getMethod("setValue", String.class).invoke(target, Integer.toString(safeMode));
            c.getMethod("setSummary", CharSequence.class)
                    .invoke(target, l2hc ? entries[safeMode] : "仅在使用 L2HC 时可用");
        } catch (ReflectiveOperationException error) {
            Log.e(TAG, "stage=l2hc_settings_quality event=refresh_failed error=" + error);
        }
    }
}
