package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.ActivityThread;
import android.app.BroadcastOptions;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Galaxy Buds manager side of the Security app's sound panel (see SecurityBudsPanel): its
 * 360 audio and head tracking switches are set through the manager's own controller service,
 * which Samsung's quick panel and widgets use.
 * <p>
 * BudsControllerService (exported, but only to Samsung's signature) takes a client Messenger
 * (what 1000) and JSON requests (what 2000, Bundle "string"). Its "set_device" request with
 * {"360_audio", "head_tracking"} updates the manager's device state, sends SET_SPATIAL_AUDIO to the
 * earbuds and reports the values to SpatialSensorManager, where BudsSettingsBridge applies them, so
 * the manager's own page, the earbuds and this module stay in step. Being the manager itself, this
 * hook may bind it; the Security app asks by broadcast, checked by sender.
 * <p>
 * The manager also publishes its switches to the Security app on every change and on request.
 */
final class BudsController {
    static final String ACTION_CONTROL = "io.github.wxxsfxyzm.codecinjector.action.BUDS_CONTROL";
    static final String ACTION_QUERY = "io.github.wxxsfxyzm.codecinjector.action.BUDS_STATE_QUERY";
    static final String ACTION_STATE = "io.github.wxxsfxyzm.codecinjector.action.BUDS_STATE";
    static final String EXTRA_SPATIAL = "spatial";
    static final String EXTRA_HEAD_TRACKING = "head_tracking";
    private static final String SERVICE_SUFFIX = ".BudsControllerService";
    private static final int MSG_REGISTER = 1000;
    private static final int MSG_REQUEST = 2000;

    private static Messenger service;
    private static Messenger client;
    private static boolean binding;
    private static int requestId;
    private static final List<JSONObject> pending = new ArrayList<>();

    private BudsController() {
    }

    /** Called once the manager process has its application. */
    static void install() {
        Handler handler = BudsPoseTap.handler();
        handler.post(new Runnable() {
            int attempts;

            @Override public void run() {
                Context context = ActivityThread.currentApplication();
                if (context == null) {
                    if (++attempts < 120) handler.postDelayed(this, 250);
                    return;
                }
                IntentFilter filter = new IntentFilter();
                filter.addAction(ACTION_CONTROL);
                filter.addAction(ACTION_QUERY);
                context.registerReceiver(new BroadcastReceiver() {
                    @Override public void onReceive(Context ctx, Intent intent) {
                        try {
                            receive(context, intent, getSentFromPackage());
                        } catch (Throwable error) {
                            BudsLog.e("stage=buds_control event=failed error=" + error);
                        }
                    }
                }, filter, null, handler, Context.RECEIVER_EXPORTED);
            }
        });
    }

    private static void receive(Context context, Intent intent, String sender) throws JSONException {
        if (!SecurityEffectGuard.PACKAGE.equals(sender)) {
            BudsLog.w("stage=buds_control rejected_sender=" + sender);
            return;
        }
        if (BudsPoseTap.device() == null) return;  // not this manager's earbuds
        if (ACTION_QUERY.equals(intent.getAction())) {
            publish(BudsSettingsBridge.spatial(), BudsSettingsBridge.headTracking());
            return;
        }
        JSONObject extra = new JSONObject();
        if (intent.hasExtra(EXTRA_SPATIAL)) {
            extra.put("360_audio", intent.getBooleanExtra(EXTRA_SPATIAL, true));
        }
        if (intent.hasExtra(EXTRA_HEAD_TRACKING)) {
            extra.put("head_tracking", intent.getBooleanExtra(EXTRA_HEAD_TRACKING, false));
        }
        if (extra.length() == 0) return;
        JSONObject request = new JSONObject()
                .put("msg_id", "set_device")
                .put("req_id", ++requestId)
                .put("extra", extra);
        BudsLog.w("stage=buds_control event=request extra=" + extra);
        synchronized (BudsController.class) {
            pending.add(request);
        }
        connect(context);
        flush();
    }

    /** Binds the manager's own BudsControllerService and registers as its client. */
    private static synchronized void connect(Context context) {
        if (service != null || binding) return;
        String name = serviceName(context);
        if (name == null) {
            BudsLog.e("stage=buds_control event=service_missing");
            return;
        }
        binding = true;
        Handler handler = BudsPoseTap.handler();
        client = new Messenger(new Handler(handler.getLooper(), message -> {
            Object obj = message.obj;
            if (obj instanceof Bundle) {
                BudsLog.w("stage=buds_control event=reply " + ((Bundle) obj).getString("string"));
            }
            return true;
        }));
        boolean bound = context.bindService(new Intent().setClassName(context.getPackageName(), name),
                new ServiceConnection() {
                    @Override public void onServiceConnected(ComponentName component, IBinder binder) {
                        Messenger messenger = new Messenger(binder);
                        try {
                            Message register = Message.obtain(null, MSG_REGISTER);
                            register.obj = client;
                            messenger.send(register);
                        } catch (RemoteException error) {
                            BudsLog.e("stage=buds_control event=register_failed error=" + error);
                            return;
                        }
                        synchronized (BudsController.class) {
                            service = messenger;
                            binding = false;
                        }
                        BudsLog.w("stage=buds_control event=connected");
                        flush();
                    }

                    @Override public void onServiceDisconnected(ComponentName component) {
                        synchronized (BudsController.class) {
                            service = null;
                        }
                    }
                }, Context.BIND_AUTO_CREATE);
        if (!bound) {
            binding = false;
            BudsLog.e("stage=buds_control event=bind_failed");
        }
    }

    private static void flush() {
        List<JSONObject> requests;
        Messenger target;
        synchronized (BudsController.class) {
            target = service;
            if (target == null || pending.isEmpty()) return;
            requests = new ArrayList<>(pending);
            pending.clear();
        }
        for (JSONObject request : requests) {
            Bundle data = new Bundle();
            data.putString("string", request.toString());
            Message message = Message.obtain(null, MSG_REQUEST);
            message.obj = data;
            try {
                target.send(message);
            } catch (RemoteException error) {
                BudsLog.e("stage=buds_control event=send_failed error=" + error);
            }
        }
    }

    private static String serviceName(Context context) {
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(),
                    PackageManager.PackageInfoFlags.of(PackageManager.GET_SERVICES));
            if (info.services == null) return null;
            for (ServiceInfo service : info.services) {
                if (service.name.endsWith(SERVICE_SUFFIX)) return service.name;
            }
        } catch (PackageManager.NameNotFoundException ignored) {
            // own package
        }
        return null;
    }

    /** The manager's 360 audio / head tracking switches, to the Security app's processes. */
    static void publish(boolean spatial, boolean headTracking) {
        Context context = ActivityThread.currentApplication();
        if (context == null) return;
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        context.sendBroadcast(new Intent(ACTION_STATE).setPackage(SecurityEffectGuard.PACKAGE)
                .putExtra(EXTRA_SPATIAL, spatial)
                .putExtra(EXTRA_HEAD_TRACKING, headTracking), null, options.toBundle());
    }
}
