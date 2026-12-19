// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector.spatial;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.util.Log;
import java.io.IOException;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/**
 * 华为耳机「独立空间音频 / Unlimited Spatial Audio」的头部追踪控制。
 *
 * <p>华为的空间音频分两种：高清空间音频在 HarmonyOS 4+ 华为手机端渲染，本项目移植不了；
 * 独立空间音频由耳机端六轴 IMU 自己解算姿态、耳机端渲染，任意手机可用，手机只下发一个
 * 三态开关命令——这正是本项目能接的「华为原版空间音效 + 头部追踪」。
 *
 * <p>协议（社区逆向，见 docs/l2hc-96k-huawei-spatial-plan.md）：走蓝牙经典 RFCOMM/SPP，
 * 帧以 0x5A 开头，命令 2B B4（AAM 设置），feature 0x18（空间音频），field 0x02：
 * <pre>
 *   5A 00 [len:u16le] 2B B4 01 01 18 02 01 [value] [crc16:u16be]
 *   value: 0=关闭, 1=头部跟踪, 2=固定
 *   CRC = CRC-16/XMODEM (poly 0x1021, init 0, 无反射, 无最终异或), 覆盖 CRC 之前所有字节
 * </pre>
 * 查询帧 5A000A002BB4010118020003009B3F 的 CRC 就是本实现算出的 0x9B3F。
 *
 * <p>此类是纯 Java + 标准 Android API，不依赖 Xposed、不依赖蓝牙进程注入，
 * 独立 App 直接连接已配对耳机下发命令。
 */
public final class HuaweiSpatial {
    private static final String TAG = "CodecInjectorSpatial";

    /** 空间音频三态，与华为协议 value 一致。 */
    public static final int MODE_OFF = 0;
    public static final int MODE_HEAD_TRACKING = 1;
    public static final int MODE_FIXED = 2;

    private static final byte MAGIC = 0x5A;
    private static final byte SERVICE = 0x2B;   // 音频服务
    private static final byte COMMAND = (byte) 0xB4;  // AAM 设置
    private static final byte FEATURE = 0x18;   // 空间音频
    private static final byte FIELD = 0x02;     // 模式字段

    /** 标准 SPP UUID，华为耳机控制通道通常在这里。 */
    private static final UUID SPP_UUID =
            UUID.fromString("00001101-0000-1000-8000-00805F9B34FB");

    private static final int CONNECT_TIMEOUT_MS = 3000;

    private HuaweiSpatial() {
    }

    /** 空间音频是否受此型号支持由耳机应答决定；这里只负责构造与发送。 */

    /**
     * 构造完整的空间音频设置帧。返回 14 字节：
     * 5A 00 09 00 2B B4 01 01 18 02 01 [value] [crc_hi] [crc_lo]
     *
     * <p>布局与 HuaweiWireFormat.Encode 一致：byte[1] 是保留的 0，
     * byte[2..3] 是帧长-5 的小端 uint16，byte[4]=service，byte[5]=command。
     */
    static byte[] buildSetFrame(int value) {
        if (value < MODE_OFF || value > MODE_FIXED) {
            throw new IllegalArgumentException("spatial value out of range: " + value);
        }
        // 固定头 6 字节 + 6 字节 TLV + 2 字节 CRC = 14 字节。
        byte[] frame = new byte[14];
        frame[0] = MAGIC;
        frame[1] = 0;  // 保留字节
        // len = 帧长 - 5 = 9，小端写入 byte[2..3]。
        frame[2] = (byte) (frame.length - 5);
        frame[3] = 0;
        frame[4] = SERVICE;
        frame[5] = COMMAND;
        // TLV: [type 0x01, len 1, feature 0x18] [type 0x02, len 1, value]
        frame[6] = 0x01;
        frame[7] = 0x01;
        frame[8] = FEATURE;
        frame[9] = FIELD;
        frame[10] = 0x01;
        frame[11] = (byte) value;
        int crc = crc16Xmodem(frame, frame.length - 2);
        frame[12] = (byte) (crc >>> 8);  // 大端
        frame[13] = (byte) crc;
        return frame;
    }

    /** CRC-16/XMODEM：poly 0x1021，初值 0，无反射，无最终异或。 */
    static int crc16Xmodem(byte[] data, int len) {
        int crc = 0;
        for (int i = 0; i < len; ++i) {
            crc ^= (data[i] & 0xFF) << 8;
            for (int bit = 0; bit < 8; ++bit) {
                if ((crc & 0x8000) != 0) crc = (crc << 1) ^ 0x1021;
                else crc <<= 1;
            }
        }
        return crc & 0xFFFF;
    }

    /**
     * 向已配对耳机下发空间音频模式。成功返回 true。
     * 依次尝试：标准 SPP UUID（secure/insecure）→ 设备 SDP 里的非音频服务 UUID →
     * 隐藏 channel 1..8。任一候选连通并写成功即返回，避免某个 UUID 占用但无响应时卡死。
     */
    public static boolean send(BluetoothDevice device, int value) {
        if (device == null) return false;
        byte[] frame = buildSetFrame(value);
        List<Candidate> candidates = new ArrayList<>();
        candidates.add(new Candidate("secure-spp", () -> device.createRfcommSocketToServiceRecord(SPP_UUID)));
        candidates.add(new Candidate("insecure-spp", () -> device.createInsecureRfcommSocketToServiceRecord(SPP_UUID)));
        // SDP 里通告的其它非音频服务 UUID：华为私有控制通道有时不在标准 SPP UUID 上。
        android.os.ParcelUuid[] uuids;
        try {
            uuids = device.getUuids();
        } catch (Throwable error) {
            uuids = null;
            Log.d(TAG, "stage=spatial_spp event=uuids_unavailable");
        }
        if (uuids != null) {
            for (android.os.ParcelUuid parcel : uuids) {
                if (parcel == null) continue;
                UUID uuid = parcel.getUuid();
                if (SPP_UUID.equals(uuid) || isAudioService(uuid)) continue;
                final UUID target = uuid;
                candidates.add(new Candidate("sdp-" + uuid,
                        () -> device.createRfcommSocketToServiceRecord(target)));
            }
        }
        for (int channel = 1; channel <= 8; ++channel) {
            final int ch = channel;
            candidates.add(new Candidate("channel-" + channel, () -> hiddenChannelSocket(device, ch)));
        }
        Exception last = null;
        for (Candidate candidate : candidates) {
            BluetoothSocket socket = null;
            try {
                socket = candidate.create();
                socket.connect();
                OutputStream out = socket.getOutputStream();
                out.write(frame);
                out.flush();
                Log.w(TAG, "stage=spatial_spp event=sent mode=" + value
                        + " via=" + candidate.label + " frame=" + hex(frame));
                return true;
            } catch (Exception error) {
                last = error;
                Log.d(TAG, "stage=spatial_spp event=fail via=" + candidate.label
                        + " error=" + error.getClass().getSimpleName());
            } finally {
                if (socket != null) {
                    try {
                        socket.close();
                    } catch (IOException ignored) {
                        // 关闭失败不影响本次发送结果。
                    }
                }
            }
        }
        Log.w(TAG, "stage=spatial_spp event=all_failed mode=" + value
                + " last=" + (last == null ? "none" : last.getClass().getSimpleName()));
        return false;
    }

    /** 标准音频服务 UUID（HFP/HSP/A2DP/AVRCP 等）不接受华为 AAM 帧，跳过。 */
    private static boolean isAudioService(UUID uuid) {
        String value = uuid.toString();
        if (!value.endsWith("-0000-1000-8000-00805f9b34fb") || !value.startsWith("0000")) {
            return false;
        }
        int serviceId;
        try {
            serviceId = Integer.parseInt(value.substring(4, 8), 16);
        } catch (NumberFormatException error) {
            return false;
        }
        // 与 HuaweiPods 的 HuaweiRfcommServicePolicy 对齐：这些服务不接受 AAM 帧。
        return AUDIO_SERVICE_IDS.contains(serviceId);
    }

    private static final java.util.Set<Integer> AUDIO_SERVICE_IDS = java.util.Set.of(
            0x1108, 0x110A, 0x110B, 0x110C, 0x110D, 0x110E, 0x110F,
            0x1112, 0x111E, 0x111F);

    /** 反射调用隐藏的 createRfcommSocket(channel)，兼容没有注册 SPP UUID 的固件。 */
    private static BluetoothSocket hiddenChannelSocket(BluetoothDevice device, int channel)
            throws Exception {
        Method method = device.getClass().getMethod("createRfcommSocket", int.class);
        return (BluetoothSocket) method.invoke(device, channel);
    }

    /** 从系统已配对设备里找第一台华为耳机（按名称关键词）。找不到返回 null。 */
    public static BluetoothDevice findHeadset(BluetoothAdapter adapter) {
        if (adapter == null) return null;
        try {
            for (BluetoothDevice device : adapter.getBondedDevices()) {
                String name = device.getName();
                if (name == null) continue;
                String lower = name.toLowerCase(java.util.Locale.ROOT);
                if (lower.contains("freebuds") || lower.contains("freeclip")
                        || lower.contains("huawei") || lower.contains("freearc")
                        || lower.contains("eyewear")) {
                    return device;
                }
            }
        } catch (SecurityException error) {
            Log.w(TAG, "stage=spatial_spp event=bonded_denied");
        }
        return null;
    }

    static String hex(byte[] bytes) {
        StringBuilder out = new StringBuilder(bytes.length * 2);
        final char[] digits = "0123456789ABCDEF".toCharArray();
        for (byte value : bytes) {
            out.append(digits[(value >>> 4) & 0xF]).append(digits[value & 0xF]);
        }
        return out.toString();
    }

    private interface SocketFactory {
        BluetoothSocket create() throws Exception;
    }

    private static final class Candidate {
        final String label;
        final SocketFactory factory;

        Candidate(String label, SocketFactory factory) {
            this.label = label;
            this.factory = factory;
        }

        BluetoothSocket create() throws Exception {
            return factory.create();
        }
    }
}
