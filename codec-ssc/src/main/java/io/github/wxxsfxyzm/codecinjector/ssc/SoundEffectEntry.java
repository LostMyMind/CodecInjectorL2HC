package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.ActivityOptions;
import android.app.ActivityThread;
import android.app.BroadcastOptions;
import android.app.PendingIntent;
import android.bluetooth.BluetoothA2dp;
import android.bluetooth.BluetoothAdapter;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/**
 * The sound effects entry of HyperOS Settings (Sound → headset sound effects), as One UI shows it
 * while Galaxy Buds are connected. While SSC is the active A2DP codec:
 * <ul>
 *   <li>the entry's summary says the Galaxy Buds' sound effects are in use;</li>
 *   <li>tapping it opens the Galaxy Buds manager's "Sound quality and effects" page (360 audio)
 *       instead of MiSound.</li>
 * </ul>
 * That page (SoundEffectActivity) is guarded by a signature|privileged permission HyperOS Settings
 * does not hold, so Settings asks the managers by ordered broadcast; the one holding the earbuds'
 * session answers with a PendingIntent for its own page, which Settings sends from the foreground.
 * With no answer (no manager running), the entry opens MiSound as before.
 * <p>
 * HyperOS blocks activity starts by a background app's PendingIntent unless the app holds its
 * "display pop-up windows while running in the background" permission, whoever sends it. In system
 * server, that one start is allowed: the page of a Buds manager, sent by a system-uid caller
 * (Settings, in the foreground as the user taps).
 */
final class SoundEffectEntry {
    static final String ACTION_PAGE = "io.github.wxxsfxyzm.codecinjector.action.BUDS_EFFECT_PAGE";
    private static final String EXTRA_PAGE = "page";
    private static final String TAG = "CodecInjectorSettings";
    // Both open MiSound's HeadsetSettingsActivity; which ones the page shows depends on the layout.
    private static final String[] KEYS = {"headset_settings", "headset_settings_sound"};
    private static final String FRAGMENT = "com.android.settings.MiuiSoundSettings";
    private static final String PAGE_SUFFIX = ".SoundEffectActivity";
    private static final String SUMMARY = "正在使用 Galaxy Buds 音效";

    /** Bound entries and their own summaries (restored when SSC is not active). */
    private static final java.util.Map<Object, CharSequence> entries = new java.util.WeakHashMap<>();
    private static boolean active;
    private static boolean receiverRegistered;

    private SoundEffectEntry() {
    }

    // ---- Settings -------------------------------------------------------------------------

    static void installSettings(XposedInterface xposed, ClassLoader loader)
            throws ReflectiveOperationException {
        // The Sound page (MiuiSoundSettings) sets the entry up itself; its controller is only
        // used for search. Bind on every resume: the fragment may have rebuilt the preference.
        Method resume = Class.forName(FRAGMENT, false, loader).getDeclaredMethod("onResume");
        xposed.hook(resume).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    Object result = chain.proceed();
                    try {
                        bind(chain.getThisObject(), loader);
                    } catch (Throwable error) {
                        Log.e(TAG, "stage=effect_entry event=bind_failed error=" + error);
                    }
                    return result;
                });
        Log.w(TAG, "stage=effect_entry event=installed");
    }

    private static void bind(Object fragment, ClassLoader loader) throws ReflectiveOperationException {
        Method find = fragment.getClass().getMethod("findPreference", CharSequence.class);
        for (String key : KEYS) {
            Object target = find.invoke(fragment, key);
            if (target != null && !entries.containsKey(target)) attach(target, key, loader);
        }
        refresh();
    }

    private static void attach(Object target, String key, ClassLoader loader)
            throws ReflectiveOperationException {
        Class<?> c = target.getClass();
        Context context = (Context) c.getMethod("getContext").invoke(target);
        registerReceiver(context.getApplicationContext());
        Class<?> listenerClass = Class.forName(
                "androidx.preference.Preference$OnPreferenceClickListener", false, loader);
        Object original = c.getMethod("getOnPreferenceClickListener").invoke(target);
        Object listener = Proxy.newProxyInstance(loader, new Class<?>[] {listenerClass},
                (proxy, method, args) -> {
                    switch (method.getName()) {
                        case "onPreferenceClick":
                            if (active) {
                                open((Context) args[0].getClass().getMethod("getContext")
                                        .invoke(args[0]), args[0]);
                                return true;
                            }
                            return original != null && (Boolean) method.invoke(original, args);
                        case "hashCode":
                            return System.identityHashCode(proxy);
                        case "equals":
                            return proxy == args[0];
                        case "toString":
                            return "BudsSoundEffectEntry";
                        default:
                            return null;
                    }
                });
        c.getMethod("setOnPreferenceClickListener", listenerClass).invoke(target, listener);
        entries.put(target, (CharSequence) c.getMethod("getSummary").invoke(target));
        Log.w(TAG, "stage=effect_entry event=bound key=" + key);
    }

    /** Re-reads whether SSC is the active A2DP codec and updates the entries' summaries. */
    private static void refresh() {
        if (entries.isEmpty()) return;
        try {
            Object any = entries.keySet().iterator().next();
            Context context = (Context) any.getClass().getMethod("getContext").invoke(any);
            boolean now = SscActive.query(context.getApplicationContext(), SoundEffectEntry::refresh);
            if (now != active) {
                Log.w(TAG, "stage=effect_entry event=state buds_effects=" + now);
            }
            active = now;
            for (java.util.Map.Entry<Object, CharSequence> entry : entries.entrySet()) {
                entry.getKey().getClass().getMethod("setSummary", CharSequence.class)
                        .invoke(entry.getKey(), now ? SUMMARY : entry.getValue());
            }
        } catch (Throwable error) {
            Log.e(TAG, "stage=effect_entry event=refresh_failed error=" + error);
        }
    }

    /** Refreshes the entry when the active device or its codec changes while it is shown. */
    private static void registerReceiver(Context context) {
        if (receiverRegistered) return;
        receiverRegistered = true;
        IntentFilter filter = new IntentFilter();
        // BluetoothA2dp.ACTION_CODEC_CONFIG_CHANGED and ACTION_ACTIVE_DEVICE_CHANGED (hidden).
        // Exported: these are protected broadcasts sent by the Bluetooth uid, which a
        // not-exported receiver of another uid never gets; only the system can send them.
        filter.addAction("android.bluetooth.a2dp.profile.action.CODEC_CONFIG_CHANGED");
        filter.addAction("android.bluetooth.a2dp.profile.action.ACTIVE_DEVICE_CHANGED");
        filter.addAction(BluetoothA2dp.ACTION_CONNECTION_STATE_CHANGED);
        filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
        context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                refresh();
            }
        }, filter, null, new Handler(Looper.getMainLooper()), Context.RECEIVER_EXPORTED);
    }

    /** Asks each manager in turn for its sound effect page; falls back to the entry's intent. */
    private static void open(Context context, Object target) {
        ask(context, target, 0);
    }

    private static void ask(Context context, Object target, int index) {
        if (index >= SscFeature.BUDS_MANAGERS.size()) {
            Log.w(TAG, "stage=effect_entry event=no_manager fallback=intent");
            try {
                Intent intent = (Intent) target.getClass().getMethod("getIntent").invoke(target);
                if (intent != null) context.startActivity(intent);
            } catch (Throwable error) {
                Log.e(TAG, "stage=effect_entry event=fallback_failed error=" + error);
            }
            return;
        }
        String manager = SscFeature.BUDS_MANAGERS.get(index);
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        Intent request = new Intent(ACTION_PAGE).setPackage(manager)
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND);
        context.sendOrderedBroadcast(request, null, options.toBundle(), new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                Bundle extras = getResultExtras(false);
                PendingIntent page = extras == null ? null
                        : extras.getParcelable(EXTRA_PAGE, PendingIntent.class);
                if (page == null || !manager.equals(page.getCreatorPackage())) {
                    ask(context, target, index + 1);
                    return;
                }
                try {
                    ActivityOptions start = ActivityOptions.makeBasic();
                    start.setPendingIntentBackgroundActivityStartMode(
                            ActivityOptions.MODE_BACKGROUND_ACTIVITY_START_ALLOW_IF_VISIBLE);
                    page.send(context, 0, null, null, null, null, start.toBundle());
                    Log.w(TAG, "stage=effect_entry event=opened manager=" + manager);
                } catch (Throwable error) {
                    Log.e(TAG, "stage=effect_entry event=open_failed manager=" + manager
                            + " error=" + error);
                    ask(context, target, index + 1);
                }
            }
        }, new Handler(Looper.getMainLooper()), 0, null, null);
    }

    // ---- System server ---------------------------------------------------------------------

    private static final String STARTER = "com.android.server.wm.ActivityStarterImpl";

    /**
     * HyperOS' ActivityStarterImpl.isAllowedStartActivity(intent, callingUid, callingPid,
     * callingPackage, realCallingUid, realCallingPid, activityInfo, ...): after it denies a start,
     * allow it only for a Buds manager's sound effect page sent by a system-uid caller.
     */
    static void installSystemServer(XposedInterface xposed, ClassLoader loader)
            throws ClassNotFoundException {
        Method target = null;
        for (Method method : Class.forName(STARTER, false, loader).getDeclaredMethods()) {
            Class<?>[] types = method.getParameterTypes();
            if (method.getName().equals("isAllowedStartActivity") && types.length >= 7
                    && types[0] == Intent.class && types[4] == int.class
                    && types[6] == ActivityInfo.class && method.getReturnType() == boolean.class) {
                target = method;
            }
        }
        if (target == null) {
            Log.e(TAG, "stage=effect_entry event=starter_missing");
            return;
        }
        xposed.hook(target).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    Object result = chain.proceed();
                    if (Boolean.TRUE.equals(result)) return result;
                    try {
                        ActivityInfo info = (ActivityInfo) chain.getArg(6);
                        int realCallingUid = (Integer) chain.getArg(4);
                        if (info != null && android.os.Process.SYSTEM_UID == realCallingUid
                                && SscFeature.isBudsManager(info.packageName)
                                && info.name.endsWith(PAGE_SUFFIX)) {
                            Log.w(TAG, "stage=effect_entry event=start_allowed page=" + info.name);
                            return true;
                        }
                    } catch (Throwable error) {  // never take system server down
                        Log.e(TAG, "stage=effect_entry event=starter_failed error=" + error);
                    }
                    return result;
                });
        Log.w(TAG, "stage=effect_entry event=starter_hooked");
    }

    // ---- Galaxy Buds manager --------------------------------------------------------------

    /** Answers Settings' request with this manager's sound effect page, if it has the earbuds. */
    static void installManager() {
        Handler handler = BudsPoseTap.handler();
        handler.post(new Runnable() {
            int attempts;

            @Override public void run() {
                Context context = ActivityThread.currentApplication();
                if (context == null) {
                    if (++attempts < 120) handler.postDelayed(this, 250);
                    return;
                }
                context.registerReceiver(new BroadcastReceiver() {
                    @Override public void onReceive(Context ctx, Intent intent) {
                        try {
                            answer(ctx, this);
                        } catch (Throwable error) {
                            BudsLog.e("stage=effect_entry event=answer_failed error=" + error);
                        }
                    }
                }, new IntentFilter(ACTION_PAGE), null, handler, Context.RECEIVER_EXPORTED);
            }
        });
    }

    private static void answer(Context context, BroadcastReceiver receiver)
            throws PackageManager.NameNotFoundException {
        if (!"com.android.settings".equals(receiver.getSentFromPackage())) {
            BudsLog.w("stage=effect_entry rejected_sender=" + receiver.getSentFromPackage());
            return;
        }
        if (BudsPoseTap.device() == null) {
            BudsLog.w("stage=effect_entry event=no_session");
            return;
        }
        String page = pageActivity(context);
        if (page == null) {
            BudsLog.e("stage=effect_entry event=page_missing");
            return;
        }
        Intent intent = new Intent().setClassName(context.getPackageName(), page)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        Bundle extras = new Bundle();
        extras.putParcelable(EXTRA_PAGE, PendingIntent.getActivity(context, 0, intent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT));
        receiver.setResultExtras(extras);
        BudsLog.w("stage=effect_entry event=answered page=" + page);
    }

    /** The manager's own SoundEffectActivity, found by its class name, not a fixed package path. */
    private static String pageActivity(Context context) throws PackageManager.NameNotFoundException {
        PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(),
                PackageManager.PackageInfoFlags.of(PackageManager.GET_ACTIVITIES));
        if (info.activities == null) return null;
        for (ActivityInfo activity : info.activities) {
            if (activity.name.endsWith(PAGE_SUFFIX)) return activity.name;
        }
        return null;
    }
}
