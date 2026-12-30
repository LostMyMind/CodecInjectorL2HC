// 作者：极昼D
package io.github.wxxsfxyzm.codecinjector.l2hc;

import android.app.ActivityThread;
import android.app.BroadcastOptions;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;
import io.github.libxposed.api.XposedInterface;
import io.github.wxxsfxyzm.codecinjector.core.Prefs;
import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;
import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.MethodMatcher;
import org.luckypray.dexkit.result.MethodData;
import org.luckypray.dexkit.result.MethodDataList;

import static io.github.wxxsfxyzm.codecinjector.l2hc.HuaweiSmartAudioBridge.*;
import static io.github.wxxsfxyzm.codecinjector.l2hc.HvsSmartAudioNotifications.*;
import static io.github.wxxsfxyzm.codecinjector.l2hc.HvsSmartAudioReflect.*;

/**
 * 华为智慧音频进程内的 UI hooks（HVS-Q2 从 HuaweiSmartAudioBridge 拆出，极昼D）。
 *
 * <p>只负责质量优先/高清空间音频卡片的 DexKit hook、视图同步与用户操作广播；
 * HVS 状态机仍在蓝牙进程，SPP 代理在 HvsSmartAudioSppProxy。
 */
final class HvsSmartAudioUiHooks {
    private HvsSmartAudioUiHooks() {
    }

    static void installQualityHooks(XposedInterface xposed, DexKitBridge bridge, ClassLoader loader) {
        HvsSmartAudioQualityHooks.installQualityHooks(xposed, bridge, loader);
    }

    // ---------------- 高清空间音频（主页卡片） ----------------

    static volatile Method spatialConnectMethod;

    static void installSpatialHooks(XposedInterface xposed, DexKitBridge bridge, ClassLoader loader) {
        // 主页卡片是否插入由 DeviceStateManager 能力位 gs.e.g(mac, "SpatialAudioWidget") 决定：
        // 非华为机没有 MBB/上一版本持久化的能力值，预取结果为 0 时卡片根本不会被构造。
        // 这里在 gs.e.h(String,String,int) 统一强制该 tag 返回 1，让 DetailPageFragment.v1 插入卡片；
        // 其余 tag 原样放行。用日志字符串定位混淆类，不依赖类名。
        // 注意 SmartAudio 这里日志是字符串拼接，dex 中的常量是 "getFunctionAbility mac : "，
        // 不是格式化串 "%s"。
        Method deviceAbility = single(bridge, MethodMatcher.create()
                .usingStrings("getFunctionAbility mac : ")
                .returnType("int")
                .paramTypes("java.lang.String", "java.lang.String", "int"), loader, "spatial_device_ability");
        if (deviceAbility == null) {
            deviceAbility = single(bridge, MethodMatcher.create()
                    .usingStrings("getFunctionAbility from cache mac : ")
                    .returnType("int")
                    .paramTypes("java.lang.String", "java.lang.String", "int"), loader, "spatial_device_ability_cache");
        }
        if (deviceAbility != null) {
            xposed.hook(deviceAbility).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        String tag = String.valueOf(chain.getArg(1));
                        if ("SpatialAudioWidget".equals(tag)
                                && isTargetMac(chain.getArg(0) instanceof String
                                        ? (String) chain.getArg(0) : null)) {
                            if (!spatialAbilityLogged) {
                                spatialAbilityLogged = true;
                                log("stage=smart_audio_spatial event=ability_force tag=" + tag + " value=1");
                            }
                            return 1;
                        }
                        return chain.proceed();
                    });
        }
        // 主页卡片能力门禁最终走 X5(boolean)：强制 true，跳过 f3()/AAM SDK/tn() 等门禁；
        // 连接态由原厂 sc(isConnected()) 写入 W 后传给 presenter，不再在这里篡改连接态（极昼D）。
        final Method x5 = single(bridge, MethodMatcher.create()
                .usingStrings("isShowIndHvs = %s, isShow = %s")
                .returnType("void")
                .paramTypes("boolean"), loader, "spatial_widget_show");
        // Xl(boolean) 是独立 HVS（耳侧渲染）回调入口；跳过它，只做手机侧高清空间音频显示。
        Method xl = single(bridge, MethodMatcher.create()
                .usingStrings("spatial audio already active, skip hideWidget from INDHVS callback")
                .returnType("void")
                .paramTypes("boolean"), loader, "spatial_widget_indhvs");
        // 主页卡片的房间/声场模式文本在 X1() 中通过 F5(roomState) 刷新；AAM 缺失时回调不会到达，
        // 这里由桥接主动调用，保证空间模式文案与选中态同步。
        Method widgetRefresh = single(bridge, MethodMatcher.create()
                .usingStrings("spatialAudioRoomState = %s")
                .returnType("void")
                .paramTypes(), loader, "spatial_widget_refresh");
        if (widgetRefresh != null) {
            spatialRefreshMethod = widgetRefresh;
            xposed.hook(widgetRefresh).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        spatialWidgetRef = new WeakReference<>(chain.getThisObject());
                        return chain.proceed();
                    });
        }
        // 设备配置里的 widgetType 若为 2，体验页只给 关闭/固定 两个页签；模块 MBB 跟随已实现，
        // 这里统一把 SpatialAudio.getWidgetType() 钳到 1，保证 关闭/固定/跟随 三档与空间模式都可选。
        Method widgetType = single(bridge, MethodMatcher.create()
                .name("getWidgetType")
                .returnType("int")
                .paramTypes(), loader, "spatial_config_widget_type");
        if (widgetType != null) {
            xposed.hook(widgetType).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> isTargetContext(chain.getThisObject(), null)
                            ? 1 : chain.proceed());
        }
        // 高清空间音频优先：手机侧 HVS 始终可用时，禁止切换到独立空间音频（普通空间音频）卡片形态。
        // setIndHvs(true) 会把 P 置 true：标题改成“空间音频”、隐藏 ll_music、状态改走 MBB 独立 HVS；
        // setIndHvsFromMbb(true) 是耳机能力回调入口；这里两者都只放行 false，true 直接吞掉。
        // 这两个方法同时存在于接口 yr.g 和实现类里，按名字全局匹配会得到 2 个结果，
        // 所以直接从 X5 所在实现类按签名取方法再 hook。
        Method setIndHvs = null;
        Method setIndHvsFromMbb = null;
        if (x5 != null) {
            Class<?> widgetClass = x5.getDeclaringClass();
            setIndHvs = findMethodDeep(widgetClass, "setIndHvs", boolean.class);
            setIndHvsFromMbb = findMethodDeep(widgetClass, "setIndHvsFromMbb", boolean.class);
        }
        // 非华为机/小米 HyperOS 上 SmartAudio 的设备状态机可能把已连接的 FreeClip 2 判成未连接，
        // v1() 会调用 sc(isConnected()) -> showWidget(false) -> 整张“高清空间音频”卡片置灰。
        // 但不能像以前那样无条件改成 true：耳机真的关闭/断开后必须放行 false，卡片才会按原厂
        // setConnectState(false) 置灰（alpha=0.38、不可点击）。因此仅在蓝牙侧确认目标仍连接时纠正误判（极昼D）。
        Method sppConnect = single(bridge, MethodMatcher.create()
                .declaredClass("com.huawei.audiodevicekit.spatialaudio.ui.widget.SpatialAudioWidget")
                .usingStrings("onSppConnected:%s")
                .returnType("void")
                .paramTypes("boolean"), loader, "spatial_connect_state");
        if (sppConnect != null) {
            spatialConnectMethod = sppConnect;
            xposed.hook(sppConnect).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!isTargetContext(chain.getThisObject(), null)) return chain.proceed();
                        boolean requested = Boolean.TRUE.equals(chain.getArg(0));
                        boolean targetConnected = HuaweiSmartAudioBridge.isHvsTargetConnected();
                        if (!requested && targetConnected) {
                            log("stage=smart_audio_spatial event=connect_force arg=false"
                                    + " reason=target_connected");
                            return chain.proceedWith(chain.getThisObject(), new Object[]{Boolean.TRUE});
                        }
                        log("stage=smart_audio_spatial event=connect_state arg=" + requested
                                + " target_connected=" + targetConnected);
                        return chain.proceed();
                    });
        }
        if (setIndHvs != null) {
            xposed.hook(setIndHvs).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object widget = chain.getThisObject();
                        boolean on = Boolean.TRUE.equals(chain.getArg(0));
                        if (on && isTargetContext(widget, null)) {
                            if (!HuaweiSmartAudioBridge.hvsFallbackIndependent) {
                                log("stage=smart_audio_spatial event=block_indhvs_widget arg=true");
                                return null;
                            }
                            Object result = chain.proceed();
                            // setIndHvs(true) 会从华为 FeatureMbbState 缓存回填选中态；缓存可能是旧模式，
                            // 回连后必须用模块内存态重新落一次 UI 选中态，避免显示成头追/固定（极昼D）。
                            Handler handler = mainHandler;
                            if (handler != null) handler.post(() -> refreshSpatialWidget(widget));
                            return result;
                        }
                        return chain.proceed();
                    });
        }
        Method setConnectState = x5 != null
                ? findMethodDeep(x5.getDeclaringClass(), "setConnectState", boolean.class) : null;
        if (setConnectState != null) {
            xposed.hook(setConnectState).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object widget = chain.getThisObject();
                        Object result = chain.proceed();
                        if (Boolean.TRUE.equals(chain.getArg(0)) && isTargetContext(widget, null)
                                && HuaweiSmartAudioBridge.hvsFallbackIndependent) {
                            Handler handler = mainHandler;
                            if (handler != null) handler.post(() -> refreshSpatialWidget(widget));
                        }
                        return result;
                    });
        }
        if (setIndHvsFromMbb != null) {
            xposed.hook(setIndHvsFromMbb).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        boolean on = Boolean.TRUE.equals(chain.getArg(0));
                        if (on && !HuaweiSmartAudioBridge.hvsFallbackIndependent
                                && isTargetContext(chain.getThisObject(), null)) {
                            log("stage=smart_audio_spatial event=block_indhvs_mbb arg=true");
                            return null;
                        }
                        return chain.proceed();
                    });
        }
        if (x5 != null) {
            xposed.hook(x5).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object widget = chain.getThisObject();
                        if (!isTargetContext(widget, null)) return chain.proceed();
                        spatialWidgetRef = new WeakReference<>(widget);
                        log("stage=smart_audio_spatial event=x5 force=true");
                        // libxposed API 102 的 proceedWith(thisObject, args) 第一个参数是 thisObject，
                        // 不能直接传 boolean，否则会抛 thisObject must be an instance of class ...。
                        Object result = chain.proceedWith(widget, new Object[]{Boolean.TRUE});
                        Handler handler = mainHandler;
                        if (handler != null) handler.post(() -> refreshSpatialWidget(widget));
                        return result;
                    });
        }
        if (xl != null) {
            xposed.hook(xl).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object widget = chain.getThisObject();
                        if (!isTargetContext(widget, null)) return chain.proceed();
                        spatialWidgetRef = new WeakReference<>(widget);
                        if (HuaweiSmartAudioBridge.hvsFallbackIndependent) {
                            // 无可用 HVS 资产：退回原厂独立空间音频（普通空间音频）回调逻辑（极昼D）。
                            log("stage=smart_audio_spatial event=xl_allow_independent arg="
                                    + chain.getArg(0));
                            return chain.proceed();
                        }
                        log("stage=smart_audio_spatial event=xl intercept arg=" + chain.getArg(0));
                        if (x5 != null) {
                            try {
                                x5.setAccessible(true);
                                x5.invoke(widget, true);
                            } catch (Throwable error) {
                                log("stage=smart_audio_spatial event=xl_show_failed error=" + error);
                            }
                        }
                        return null;
                    });
        }
        // as.p.xn(service, connected, support)：实验室开关回调；强制走 showWidget 分支，
        // 防止外部 AAM 的 getLaboratorySpatialAudioSwitch 返回 false 把卡片藏回去。
        Method labCallback = single(bridge, MethodMatcher.create()
                .addInvoke("Lcom/huawei/audiodevicekit/drouter/core/spatialaudio/SpatialAudioWidgetService;->hideWidget()V")
                .modifiers(Modifier.STATIC)
                .returnType("void"), loader, "spatial_lab_callback");
        if (labCallback != null) {
            xposed.hook(labCallback).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object service = chain.getArg(0);
                        if (!isTargetContext(service, null)) return chain.proceed();
                        boolean connect = Boolean.TRUE.equals(chain.getArg(1));
                        if (service != null) {
                            try {
                                Method show = findMethodDeep(service.getClass(), "showWidget", boolean.class);
                                if (show != null) {
                                    show.setAccessible(true);
                                    show.invoke(service, connect);
                                }
                            } catch (Throwable error) {
                                log("stage=smart_audio_spatial event=lab_show_failed error=" + error);
                            }
                        }
                        return null;
                    });
        }

        // 不进入独立空间音频分支（P=true）；FreeClip2 支持独立 HVS，但那条路与 L2HC 互斥。
        Method yn = single(bridge, MethodMatcher.create()
                .usingStrings("isSupport INDHVS: %s")
                .returnType("void")
                .paramTypes("java.lang.String"), loader, "spatial_presenter_indhvs");
        if (yn != null) {
            xposed.hook(yn).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!isTargetMac(chain.getArg(0) instanceof String
                                ? (String) chain.getArg(0) : null)) return chain.proceed();
                        if (HuaweiSmartAudioBridge.hvsFallbackIndependent) {
                            // 无可用 HVS 资产：放行原厂独立空间音频能力探测（极昼D）。
                            log("stage=smart_audio_spatial event=allow_indhvs_capability");
                            return chain.proceed();
                        }
                        log("stage=smart_audio_spatial event=block_indhvs");
                        return null;
                    });
        }

        // AAM 能力查询：直接回调 true，绕过 AAM SDK 未安装/未连接。
        Method support = single(bridge, MethodMatcher.create()
                .usingStrings("getAamSupportSpatialAudio")
                .returnType("void"), loader, "spatial_repo_support");
        if (support != null) {
            xposed.hook(support).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!isTargetContext(chain.getArg(0), null)) return chain.proceed();
                        invokeBooleanCallback(chain.getArg(1), true);
                        return null;
                    });
        }

        // 设置模式：zr.k.q0(String, api.b.d)，d.getMode() 0=OFF/1=FOLLOW/2=FIXED。
        Method setMode = single(bridge, MethodMatcher.create()
                .usingStrings("setSpatialAudio()")
                .returnType("boolean"), loader, "spatial_repo_set_mode");
        if (setMode != null) {
            xposed.hook(setMode).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!isTargetMac(chain.getArg(0) instanceof String
                                ? (String) chain.getArg(0) : null)) return chain.proceed();
                        int mode = intFromModeArg(chain.getArg(1));
                        if (mode >= 0) onUserSpatialMode(mode);
                        return true;
                    });
        }

        // 回退独立空间音频卡片（P=true）：点击模式走 api.a.Q(String, b.d)，不经 zr.k.q0。
        // 回退态截住原厂直发 B4，统一改走 onUserSpatialMode 的 AAC/L2HC 联动（极昼D）。
        Method independentMode = single(bridge, MethodMatcher.create()
                .declaredClass("com.huawei.audiodevicekit.spatialaudio.api.a")
                .name("Q")
                .returnType("void")
                .paramTypes("java.lang.String", "com.huawei.audiodevicekit.spatialaudio.api.b.d"),
                loader, "spatial_independent_set_mode");
        if (independentMode == null) {
            try {
                Class<?> apiClass = Class.forName("com.huawei.audiodevicekit.spatialaudio.api.a", false, loader);
                for (Method candidate : apiClass.getDeclaredMethods()) {
                    if ("Q".equals(candidate.getName()) && candidate.getParameterCount() == 2
                            && candidate.getParameterTypes()[0] == String.class) {
                        independentMode = candidate;
                        break;
                    }
                }
            } catch (Throwable ignored) {
            }
        }
        if (independentMode != null) {
            xposed.hook(independentMode).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        String mac = chain.getArg(0) instanceof String ? (String) chain.getArg(0) : null;
                        if (!isTargetMac(mac) || !HuaweiSmartAudioBridge.hvsFallbackIndependent) {
                            return chain.proceed();
                        }
                        int mode = intFromModeArg(chain.getArg(1));
                        if (mode < 0) return chain.proceed();
                        onUserSpatialMode(mode);
                        log("stage=smart_audio_spatial event=ind_mode_intercept mode=" + mode);
                        return null;
                    });
        }
        // 查询模式：zr.k.J(String)，返回本地同步的 0/1/2。
        Method getMode = single(bridge, MethodMatcher.create()
                .usingStrings("getSpatialAudioState()")
                .returnType("int")
                .paramTypes("java.lang.String"), loader, "spatial_repo_get_mode");
        if (getMode != null) {
            xposed.hook(getMode).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> isTargetMac(chain.getArg(0) instanceof String
                            ? (String) chain.getArg(0) : null) ? spatialMode : chain.proceed());
        }

        // 房间状态：zr.k.J3(EnumC0159b) / zr.k.D(String)。
        Method setRoom = single(bridge, MethodMatcher.create()
                .usingStrings("setSpatialAudioRoomState()")
                .returnType("boolean"), loader, "spatial_repo_set_room");
        if (setRoom != null) {
            xposed.hook(setRoom).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!isTargetContext(chain.getThisObject(), null)) return chain.proceed();
                        int room = intFromModeArg(chain.getArg(0));
                        if (room >= 0) onUserSpatialRoom(room);
                        return true;
                    });
        }
        Method getRoom = single(bridge, MethodMatcher.create()
                .usingStrings("getSpatialAudioRoomState()")
                .returnType("int")
                .paramTypes("java.lang.String"), loader, "spatial_repo_get_room");
        if (getRoom != null) {
            xposed.hook(getRoom).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> isTargetContext(chain.getThisObject(), null)
                            ? spatialRoom : chain.proceed());
        }
        log("stage=smart_audio_spatial event=installed show=" + describe(x5)
                + " ability=" + describe(deviceAbility)
                + " conn=" + describe(sppConnect)
                + " indhvs=" + describe(xl) + " lab=" + describe(labCallback) + " yn=" + describe(yn)
                + " support=" + describe(support) + " setMode=" + describe(setMode)
                + " getMode=" + describe(getMode) + " setRoom=" + describe(setRoom)
                + " getRoom=" + describe(getRoom) + " refresh=" + describe(widgetRefresh) + " widgetType=" + describe(widgetType)
                + " setIndHvs=" + describe(setIndHvs) + " setIndHvsMbb=" + describe(setIndHvsFromMbb)
                + " indMode=" + describe(independentMode));
    }


    private static String objectMac(Object obj) {
        if (obj == null) return null;
        try {
            Method mac = findMethodDeep(obj.getClass(), "getCurrentDeviceMac");
            if (mac == null) mac = findMethodDeep(obj.getClass(), "getMac");
            if (mac == null) mac = findMethodDeep(obj.getClass(), "getAddress");
            if (mac != null) {
                mac.setAccessible(true);
                Object value = mac.invoke(obj);
                String normalized = normalizeMac(value instanceof String ? (String) value : null);
                if (normalized != null) return normalized;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private static String targetMac() {
        return normalizeMac(HuaweiSmartAudioBridge.hvsTargetAddr);
    }

    private static boolean isTargetMac(String mac) {
        String target = targetMac();
        String normalized = normalizeMac(mac);
        return target != null && normalized != null && target.equalsIgnoreCase(normalized);
    }

    private static boolean isTargetContext(Object subject, String explicitMac) {
        String target = targetMac();
        if (target == null) return false;
        String current = normalizeMac(explicitMac);
        if (current == null) current = objectMac(subject);
        if (current == null) current = HuaweiSmartAudioBridge.currentSmartAudioMac();
        if (current == null) current = objectMac(spatialWidgetRef != null ? spatialWidgetRef.get() : null);
        return current != null && target.equalsIgnoreCase(current);
    }

    private static void onUserSpatialMode(int mode) {
        if (mode < 0 || mode > 2) return;
        spatialMode = mode;
        confirmedSpatialMode = mode;
        confirmedSpatialRoom = spatialRoom;
        Context context = currentContext();
        if (context != null) prefs(context).edit().putInt(KEY_SPATIAL_MODE, mode).apply();
        if (mode == 0) {
            pendingHvsFaultNotify = false;
            cancelHvsFaultNotification(context, "mode_off");
        } else {
            pendingHvsFaultNotify = true;
            maybeNotifyHvsFault(context, "user_mode");
        }
        send(new Intent(ACTION_SPATIAL_SET).putExtra(EXTRA_SPATIAL_MODE, mode));
        log("stage=smart_audio_spatial event=user_mode mode=" + mode);
    }

    // 高清空间音频 fail-closed 提示：低重要性、一次性、可划掉；同故障不重复弹（极昼D）。

    private static void onUserSpatialRoom(int room) {
        // SmartAudio 的四个声场模式：0=默认(FIDELITY)，1=听书(BOOK)，2=影院(MOVIE)，3=音乐厅(MUSIC)。
        // 这里只上传用户模式；佩戴分组与最终 room_00..24 索引由蓝牙进程的 HvsRoomMapper 统一换算。
        if (room < 0 || room > 4) return;
        spatialRoom = room;
        confirmedSpatialRoom = room;
        Context context = currentContext();
        if (context != null) prefs(context).edit().putInt(KEY_SPATIAL_ROOM, room).apply();
        send(new Intent(ACTION_ROOM_SET).putExtra(EXTRA_SPATIAL_ROOM, room));
        log("stage=smart_audio_spatial event=user_room_mode user_room=" + room);
    }


    static void applySpatialConnectState(boolean connected) {
        Handler handler = mainHandler;
        Runnable task = () -> {
            Object widget = spatialWidgetRef != null ? spatialWidgetRef.get() : null;
            Method connect = spatialConnectMethod;
            if (widget == null || connect == null) return;
            try {
                connect.setAccessible(true);
                connect.invoke(widget, connected);
                log("stage=smart_audio_spatial event=connect_refresh connected=" + connected);
            } catch (Throwable error) {
                log("stage=smart_audio_spatial event=connect_refresh_failed error=" + error);
            }
        };
        if (handler != null) handler.post(task);
        else task.run();
    }

    static void refreshUi() {
        Handler handler = mainHandler;
        if (handler == null) return;
        handler.post(() -> {
            WeakReference<Object> viewRef = qualityViewRef;
            Object view = viewRef != null ? viewRef.get() : null;
            if (view != null) HvsSmartAudioQualityHooks.applyQualityView(view, qualityPreferred);
            WeakReference<Object> smartRef = smartHdViewRef;
            Object smartView = smartRef != null ? smartRef.get() : null;
            if (smartView != null) HvsSmartAudioQualityHooks.applySmartHdView(smartView, qualityPreferred);
            WeakReference<Object> widgetRef = spatialWidgetRef;
            Object widget = widgetRef != null ? widgetRef.get() : null;
            if (widget != null) refreshSpatialWidget(widget);
        });
    }


    private static void refreshSpatialWidget(Object widget) {
        try {
            // 原 X1()（字符串锚点 spatialAudioRoomState = %s）只刷新声场文本/显隐，不刷新选中态；
            // 选中态单独按模块状态落回，避免回连时 setIndHvs(true) 用华为缓存覆盖成头追/固定（极昼D）。
            Method refresh = spatialRefreshMethod;
            if (refresh != null) {
                refresh.setAccessible(true);
                refresh.invoke(widget);
            } else {
                Method setState = findMethodDeep(widget.getClass(), "setSpatialAudioState", int.class);
                if (setState != null) {
                    setState.setAccessible(true);
                    setState.invoke(widget, spatialMode);
                }
            }
            applySpatialModeSelection(widget);
        } catch (Throwable error) {
            log("stage=smart_audio_spatial event=refresh_failed error=" + error);
        }
    }

    private static void applySpatialModeSelection(Object widget) {
        try {
            String setterName;
            if (spatialMode == 0) setterName = "setSpatialAudioOff";
            else if (spatialMode == 1) setterName = "setSpatialAudioFollow";
            else if (spatialMode == 2) setterName = "setSpatialAudioFixed";
            else return;
            Method setter = findMethodDeep(widget.getClass(), setterName, boolean.class);
            if (setter == null) {
                log("stage=smart_audio_spatial event=mode_select_missing mode=" + spatialMode);
                return;
            }
            setter.setAccessible(true);
            setter.invoke(widget, true);
        } catch (Throwable error) {
            log("stage=smart_audio_spatial event=mode_select_failed mode=" + spatialMode + " error=" + error);
        }
    }
}
