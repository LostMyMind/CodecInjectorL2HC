package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.ActivityThread;
import android.app.BroadcastOptions;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Resources;
import android.os.Handler;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.MethodMatcher;
import org.luckypray.dexkit.result.FieldData;
import org.luckypray.dexkit.result.MethodData;
import org.luckypray.dexkit.result.MethodDataList;
import org.luckypray.dexkit.result.UsingFieldData;

/**
 * The Security app's sound enhancement panel (video toolbox floating window) while the Galaxy Buds
 * own the sound effect (see SecurityEffectGuard): its "immersive sound" switch becomes the Buds'
 * 360 audio (and is labelled so), its "head tracking" switch the Buds' head tracking. Both are set
 * through the Buds manager (BudsController), and show the manager's state.
 * <p>
 * The panel's switch items are one obfuscated class (SrsSettingsModel), found by DexKit from the
 * keys it reports ("immersive_sound_switch", "head_tracking"). Its methods are told apart by shape:
 * <ul>
 *   <li>key: the method returning those keys;</li>
 *   <li>click: (View, listener), logging "\tlistener=";</li>
 *   <li>enabled: one callback parameter, answered asynchronously;</li>
 *   <li>state: the getter of the boolean field its private toggle flips.</li>
 * </ul>
 * Everything else, and every other time, stays HyperOS' own.
 */
final class SecurityBudsPanel {
    private static final String TAG = "CodecInjectorSecurity";
    private static final String KEY_IMMERSIVE = "immersive_sound_switch";
    private static final String KEY_HEAD_TRACKING = "head_tracking";
    private static final String SPATIAL_TITLE = "360 音频";

    private static Method keyMethod;
    private static volatile Boolean spatial;
    private static volatile Boolean headTracking;
    private static boolean registered;

    private SecurityBudsPanel() {
    }

    static void install(XposedInterface xposed, String apkPath, ClassLoader loader)
            throws ReflectiveOperationException {
        System.loadLibrary("dexkit");
        try {
            hideDolby(xposed, apkPath, loader);
        } catch (Throwable error) {
            Log.e(TAG, "stage=buds_panel event=dolby_failed error=" + error);
        }
        Method click = null;
        Method enabled = null;
        Method state = null;
        Method supported = null;
        Method binder = null;
        try (DexKitBridge bridge = DexKitBridge.create(apkPath)) {
            MethodDataList keys = bridge.findMethod(FindMethod.create().matcher(MethodMatcher.create()
                    .usingStrings(KEY_IMMERSIVE, KEY_HEAD_TRACKING)
                    .returnType("java.lang.String")
                    .paramTypes()));
            if (keys.size() != 1) {
                Log.e(TAG, "stage=buds_panel event=lookup_failed target=key matches=" + keys.size());
                return;
            }
            String itemClass = keys.get(0).getDeclaredClassName();
            keyMethod = keys.get(0).getMethodInstance(loader);
            org.luckypray.dexkit.result.ClassData classData = bridge.getClassData(itemClass);
            if (classData == null) {
                Log.e(TAG, "stage=buds_panel event=lookup_failed target=class");
                return;
            }
            MethodDataList methods = classData.getMethods();
            FieldData stateField = null;
            for (MethodData method : methods) {
                // The private toggle: void, no parameters, flips the state field.
                if (Modifier.isPrivate(method.getModifiers()) && method.getParamCount() == 0
                        && "void".equals(method.getReturnTypeName())) {
                    for (UsingFieldData using : method.getUsingFields()) {
                        if (using.getUsingType().isWrite()
                                && "boolean".equals(using.getField().getTypeName())) {
                            stateField = using.getField();
                        }
                    }
                }
            }
            MethodData stateData = null;
            MethodData enabledData = null;
            for (MethodData method : methods) {
                if (!method.isMethod() || Modifier.isStatic(method.getModifiers())) continue;
                java.util.List<String> params = method.getParamTypeNames();
                if (params.size() == 2 && "android.view.View".equals(params.get(0))
                        && method.getUsingStrings().contains("\tlistener=")) {
                    click = method.getMethodInstance(loader);
                } else if (params.size() == 1 && "void".equals(method.getReturnTypeName())
                        && params.get(0).startsWith(itemClass + "$")) {
                    // Its own callback interface (the click listener is the second parameter of
                    // click, onClick takes a View).
                    enabled = method.getMethodInstance(loader);
                    enabledData = method;
                } else if (params.isEmpty() && "boolean".equals(method.getReturnTypeName())
                        && stateField != null && method.getInvokes().isEmpty()
                        && method.getUsingFields().size() == 1
                        && method.getUsingFields().get(0).getField().equals(stateField)) {
                    state = method.getMethodInstance(loader);
                    stateData = method;
                } else if (params.isEmpty() && "boolean".equals(method.getReturnTypeName())
                        && Modifier.isPublic(method.getModifiers())
                        && !method.getInvokes().isEmpty()) {
                    // Whether the item is shown: asks the effect utilities.
                    supported = method.getMethodInstance(loader);
                }
            }
            if (stateData != null && enabledData != null) {
                // The panel's view binder: reads the item's state and asks for its enabled state.
                MethodDataList binders = bridge.findMethod(FindMethod.create().matcher(
                        MethodMatcher.create()
                                .addInvoke(stateData.getDescriptor())
                                .addInvoke(enabledData.getDescriptor())));
                if (binders.size() == 1) binder = binders.get(0).getMethodInstance(loader);
            }
        }
        if (click == null || enabled == null || state == null || supported == null) {
            Log.e(TAG, "stage=buds_panel event=lookup_failed click=" + (click != null)
                    + " enabled=" + (enabled != null) + " state=" + (state != null)
                    + " supported=" + (supported != null));
            return;
        }
        keyMethod.setAccessible(true);
        xposed.hook(state).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    Boolean value = value(chain.getThisObject());
                    return value != null ? value : chain.proceed();
                });
        xposed.hook(supported).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> switchOf(chain.getThisObject()) != null
                        ? Boolean.TRUE : chain.proceed());
        xposed.hook(enabled).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    if (switchOf(chain.getThisObject()) == null || chain.getArg(0) == null) {
                        return chain.proceed();
                    }
                    callback(chain.getArg(0), true);
                    return null;
                });
        xposed.hook(click).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    String key = switchOf(chain.getThisObject());
                    if (key == null) return chain.proceed();
                    toggle(key);
                    if (chain.getArg(1) != null) callback(chain.getArg(1), null);
                    return null;
                });
        if (binder != null) {
            // After the panel binds one of our items: its switch is enabled (the panel enables
            // the immersive sound switch from AudioEffectCenter.isEffectAvailable, which the
            // guard answers false), and the immersive sound item reads as 360 audio.
            xposed.hook(binder).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object result = chain.proceed();
                        String key = switchOf(chain.getArg(0));
                        if (key != null) present(chain.getThisObject(), key);
                        return result;
                    });
        }
        Log.w(TAG, "stage=buds_panel event=installed click=" + click.getName() + " enabled="
                + enabled.getName() + " state=" + state.getName() + " supported="
                + supported.getName() + " binder=" + (binder == null ? null
                        : binder.getDeclaringClass().getName() + "." + binder.getName())
                );
    }

    private static final String DOLBY = "VIDEO_DOLBY";

    /**
     * The floating window's Dolby button, hidden while the Buds own the sound effect: its
     * buttons are items of one group class, whose function type is an enum (VIDEO_DOLBY, ...;
     * names kept). The group's item list getter leaves the Dolby item out.
     */
    private static void hideDolby(XposedInterface xposed, String apkPath, ClassLoader loader)
            throws ReflectiveOperationException {
        java.util.List<Method> readers = new java.util.ArrayList<>();
        java.lang.reflect.Field listField = null;
        Class<?> itemClass = null;
        Class<?> typeClass;
        try (DexKitBridge bridge = DexKitBridge.create(apkPath)) {
            MethodDataList enums = bridge.findMethod(FindMethod.create().matcher(MethodMatcher.create()
                    .name("<clinit>")
                    .usingStrings(DOLBY, "SRS_PREMIUM_SOUND", "VIDEO_DOLBY_VISION")));
            if (enums.size() != 1) {
                Log.e(TAG, "stage=buds_panel event=lookup_failed target=type matches=" + enums.size());
                return;
            }
            String type = enums.get(0).getDeclaredClassName();
            // The button: constructed from (title, icon, function type).
            MethodDataList items = bridge.findMethod(FindMethod.create().matcher(MethodMatcher.create()
                    .name("<init>")
                    .paramTypes("int", "int", type)));
            // The group: adds buttons one by one into a list field, and hands the list out.
            for (MethodData candidate : items) {
                String item = candidate.getDeclaredClassName();
                MethodDataList adds = bridge.findMethod(FindMethod.create().matcher(
                        MethodMatcher.create().paramTypes(item).returnType("void")));
                for (MethodData add : adds) {
                    if (add.getDeclaredClassName().equals(item)) continue;
                    org.luckypray.dexkit.result.ClassData group =
                            bridge.getClassData(add.getDeclaredClassName());
                    if (group == null) continue;
                    FieldData field = null;
                    for (MethodData method : group.getMethods()) {
                        if (method.isMethod() && method.getParamCount() == 0
                                && "java.util.List".equals(method.getReturnTypeName())) {
                            for (UsingFieldData using : method.getUsingFields()) {
                                if ("java.util.List".equals(using.getField().getTypeName())) {
                                    field = using.getField();
                                }
                            }
                        }
                    }
                    if (field == null) continue;
                    // Every method reading the list (the view builder, the page count, the
                    // getter, ...), apart from the constructor and the adder.
                    for (MethodData method : group.getMethods()) {
                        if (!method.isMethod() || method.getDescriptor().equals(add.getDescriptor())) {
                            continue;
                        }
                        for (UsingFieldData using : method.getUsingFields()) {
                            if (using.getUsingType().isRead() && using.getField().equals(field)) {
                                readers.add(method.getMethodInstance(loader));
                                break;
                            }
                        }
                    }
                    listField = field.getFieldInstance(loader);
                    itemClass = candidate.getClassInstance(loader);
                    break;
                }
                if (listField != null) break;
            }
            typeClass = Class.forName(type, false, loader);
        }
        if (listField == null || readers.isEmpty()) {
            Log.e(TAG, "stage=buds_panel event=lookup_failed target=group_list");
            return;
        }
        Method typeOf = null;
        for (Method method : itemClass.getDeclaredMethods()) {
            if (method.getParameterCount() == 0 && method.getReturnType() == typeClass) typeOf = method;
        }
        if (typeOf == null) {
            Log.e(TAG, "stage=buds_panel event=lookup_failed target=button_type");
            return;
        }
        typeOf.setAccessible(true);
        listField.setAccessible(true);
        Method getType = typeOf;
        java.lang.reflect.Field field = listField;
        java.util.List<String> names = new java.util.ArrayList<>();
        for (Method reader : readers) {
            names.add(reader.getName());
            // While it runs, the group's list is a copy without the Dolby button; then restored.
            xposed.hook(reader).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object group = chain.getThisObject();
                        if (!SecurityEffectGuard.active() || group == null) return chain.proceed();
                        Object original = field.get(group);
                        if (!(original instanceof java.util.List)) return chain.proceed();
                        java.util.List<Object> kept = new java.util.ArrayList<>();
                        for (Object element : (java.util.List<?>) original) {
                            Object kind = getType.getDeclaringClass().isInstance(element)
                                    ? getType.invoke(element) : null;
                            if (kind instanceof Enum && DOLBY.equals(((Enum<?>) kind).name())) {
                                continue;
                            }
                            kept.add(element);
                        }
                        if (kept.size() == ((java.util.List<?>) original).size()) {
                            return chain.proceed();
                        }
                        field.set(group, kept);
                        try {
                            Object result = chain.proceed();
                            // The getter hands out the copy; callers that keep it see no Dolby.
                            return result;
                        } finally {
                            field.set(group, original);
                        }
                    });
        }
        Log.w(TAG, "stage=buds_panel event=dolby_hidden group=" + listField.getDeclaringClass()
                .getName() + " readers=" + names);
    }

    /** The Buds switch an item stands for while the Buds own the sound effect, or null. */
    private static String switchOf(Object item) {
        if (!SecurityEffectGuard.active() || item == null) return null;
        try {
            Object key = keyMethod.invoke(item);
            return KEY_IMMERSIVE.equals(key) || KEY_HEAD_TRACKING.equals(key) ? (String) key : null;
        } catch (ReflectiveOperationException error) {
            return null;
        }
    }

    private static Boolean value(Object item) {
        String key = switchOf(item);
        if (key == null) return null;
        return KEY_IMMERSIVE.equals(key) ? spatial : headTracking;
    }

    private static void toggle(String key) {
        Context context = ActivityThread.currentApplication();
        if (context == null) return;
        Intent intent = new Intent(BudsController.ACTION_CONTROL);
        if (KEY_IMMERSIVE.equals(key)) {
            boolean next = spatial == null || !spatial;
            spatial = next;
            intent.putExtra(BudsController.EXTRA_SPATIAL, next);
        } else {
            boolean next = headTracking == null || !headTracking;
            headTracking = next;
            intent.putExtra(BudsController.EXTRA_HEAD_TRACKING, next);
        }
        Log.w(TAG, "stage=buds_panel event=toggle key=" + key + " spatial=" + spatial
                + " head_tracking=" + headTracking);
        sendToManagers(context, intent);
    }

    private static final String SPATIAL_SUMMARY = "由 Galaxy Buds 管理器控制的 360 音频";

    /** The bound item's views (fields of the panel's view holder): switch enabled, labels. */
    private static void present(Object holder, String key) {
        Context context = ActivityThread.currentApplication();
        java.util.Set<String> titles = texts(context, "vb_video_effects_immersion_sound");
        java.util.Set<String> summaries = texts(context,
                "vb_video_effects_immersion_sound_summary",
                "vb_video_effects_immersion_sound_summary_new");
        for (Class<?> type = holder.getClass(); type != null && type != Object.class;
                type = type.getSuperclass()) {
            for (java.lang.reflect.Field field : type.getDeclaredFields()) {
                if (Modifier.isStatic(field.getModifiers())) continue;
                try {
                    field.setAccessible(true);
                    Object view = field.get(holder);
                    if (view instanceof android.widget.CompoundButton) {
                        ((android.view.View) view).setEnabled(true);
                    } else if (view instanceof android.view.View && KEY_IMMERSIVE.equals(key)) {
                        relabel((android.view.View) view, titles, summaries);
                    }
                } catch (ReflectiveOperationException | RuntimeException error) {
                    Log.e(TAG, "stage=buds_panel event=present_failed error=" + error);
                }
            }
        }
    }

    /** The app's strings with these resource names (not obfuscated), as shown. */
    private static java.util.Set<String> texts(Context context, String... names) {
        java.util.Set<String> texts = new java.util.HashSet<>();
        if (context == null) return texts;
        Resources resources = context.getResources();
        for (String name : names) {
            int id = resources.getIdentifier(name, "string", context.getPackageName());
            if (id != 0) texts.add(resources.getString(id));
        }
        return texts;
    }

    private static void relabel(android.view.View view, java.util.Set<String> titles,
            java.util.Set<String> summaries) {
        if (view instanceof android.view.ViewGroup) {
            android.view.ViewGroup group = (android.view.ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) {
                relabel(group.getChildAt(i), titles, summaries);
            }
        } else if (view instanceof android.widget.TextView
                && !(view instanceof android.widget.CompoundButton)) {
            android.widget.TextView text = (android.widget.TextView) view;
            CharSequence current = text.getText();
            if (current == null) return;
            if (titles.contains(current.toString())) text.setText(SPATIAL_TITLE);
            else if (summaries.contains(current.toString())) text.setText(SPATIAL_SUMMARY);
        }
    }

    /** Calls the single method of a callback interface (with a boolean, or none). */
    private static void callback(Object target, Boolean value) {
        for (Class<?> type : target.getClass().getInterfaces()) {
            for (Method method : type.getMethods()) {
                if (!Modifier.isAbstract(method.getModifiers())) continue;
                try {
                    if (value != null && method.getParameterCount() == 1
                            && method.getParameterTypes()[0] == boolean.class) {
                        method.invoke(target, value);
                        return;
                    }
                    if (value == null && method.getParameterCount() == 0) {
                        method.invoke(target);
                        return;
                    }
                } catch (ReflectiveOperationException error) {
                    Log.e(TAG, "stage=buds_panel event=callback_failed error=" + error);
                }
            }
        }
    }

    /** Called when the Buds start owning the sound effect: follow the manager's switches. */
    static synchronized void onOwned(Context context, Handler handler) {
        if (!registered) {
            registered = true;
            context.registerReceiver(new BroadcastReceiver() {
                @Override public void onReceive(Context ctx, Intent intent) {
                    if (!SscFeature.isBudsManager(getSentFromPackage())) return;
                    spatial = intent.getBooleanExtra(BudsController.EXTRA_SPATIAL, true);
                    headTracking = intent.getBooleanExtra(BudsController.EXTRA_HEAD_TRACKING, false);
                }
            }, new IntentFilter(BudsController.ACTION_STATE), null, handler,
                    Context.RECEIVER_EXPORTED);
        }
        sendToManagers(context, new Intent(BudsController.ACTION_QUERY));
    }

    private static void sendToManagers(Context context, Intent intent) {
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        for (String manager : SscFeature.BUDS_MANAGERS) {
            context.sendBroadcast(new Intent(intent).setPackage(manager), null, options.toBundle());
        }
    }
}
