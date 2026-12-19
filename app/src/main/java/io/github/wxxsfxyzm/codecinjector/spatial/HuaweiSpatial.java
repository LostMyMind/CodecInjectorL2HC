// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector.spatial;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.UUID;

/**
 * 华为耳机「独立空间音频 / Unlimited spatial audio」的头部追踪控制。
 *
 * <p>协议事实（与 HuaweiPods / EncoDeck 的开源实现逐字节核对）：
 * <ul>
 *   <li>传输：蓝牙经典 RFCOMM/SPP，标准 SPP UUID，常见 channel 1（Pro 3 / FreeClip 2）
 *       或 16（5i）；</li>
 *   <li>帧：{@code 5A [len:u16be] 00 [svc] [cmd] <TLV...> [crc16:u16be]}，
 *       CRC-16/XMODEM 覆盖 CRC 之前所有字节；</li>
 *   <li>空间音频：svc=0x2B、cmd=0xB4、feature=0x18、field=0x02，
 *       value 0=关闭 / 1=头部跟踪 / 2=固定；</li>
 *   <li><b>写完必须回读</b>：耳机在状态帧里回 {@code 2B B4 01 01 18 02 01 [mode]}，
 *       只写不读无法确认设置是否真的被接受。</li>
 * </ul>
 *
 * <p>三态写帧（已与 HuaweiPods 的抓包向量逐字节比对）：
 * <pre>
 *   关闭      5A0009002BB401011802010060ED
 *   头部跟踪  5A0009002BB401011802010170CC
 *   固定      5A0009002BB401011802010240AF
 * </pre>
 *
 * <p>兼容性边界：只有支持「独立空间音频」的机型（FreeClip 2 / FreeBuds 7i /
 * FreeBuds Pro 5 等）能通过耳机端渲染在非华为手机上听到头部追踪效果。
 * 「高清空间音频」机型（FreeBuds Pro 2/3、FreeBuds 6 等）需要华为手机侧渲染，
 * 写入可能成功但不会产生头随动听感。
 */
public final class HuaweiSpatial {
    private static final String TAG = "CodecInjectorSpatial";

    public static final int MODE_OFF = 0;
    public static final int MODE_HEAD_TRACKING = 1;
    public static final int MODE_FIXED = 2;
    public static final int MODE_UNKNOWN = -1;

    private static final byte MAGIC = 0x5A;
    private static final byte SERVICE = 0x2B;
    private static final byte COMMAND = (byte) 0xB4;
    private static final byte FEATURE = 0x18;
    private static final byte FIELD_MODE = 0x02;
    // 华为头部追踪是两层：0x18 设空间模式，0x0B 开关耳机端六轴 IMU 的头动采集。
    // 只设 0x18=头部跟踪而不开 0x0B，回读模式正确但 IMU 不工作 → 没有头随动听感。
    // HuaweiPods 把两者做成两个独立开关，这里按空间模式联动。
    private static final byte FEATURE_HEAD_MOTION = 0x0B;

    /** 状态回报里 {2B B4 01 01 18 02 01} 之后紧跟模式字节。 */
    private static final byte[] STATE_PREFIX = {
            SERVICE, COMMAND, 0x01, 0x01, FEATURE, FIELD_MODE, 0x01};

    /** 头动采集开关的权威帧（与 HuaweiPods 抓包一致，CRC 已校验）。 */
    static final byte[] HEAD_MOTION_ON =
            fromHex("5A0009002BB401010B020101F0B7");
    static final byte[] HEAD_MOTION_OFF =
            fromHex("5A0009002BB401010B020100E096");

    private static final UUID SPP_UUID =
            UUID.fromString("00001101-0000-1000-8000-00805F9B34FB");

    private static final int CONNECT_TIMEOUT_MS = 2500;
    private static final int READ_WINDOW_MS = 1800;

    /** 每个设备一个常驻会话：华为耳机要求在同一 SPP 会话里写完再读。 */
    private static final java.util.Map<String, Session> SESSIONS =
            new java.util.HashMap<>();

    private HuaweiSpatial() {
    }

    /** 一次操作的结果：写是否成功、耳机是否回读确认、回读到的模式。 */
    public static final class Result {
        public final boolean written;
        public final boolean confirmed;
        public final int reportedMode;
        public final String detail;

        Result(boolean written, boolean confirmed, int reportedMode, String detail) {
            this.written = written;
            this.confirmed = confirmed;
            this.reportedMode = reportedMode;
            this.detail = detail;
        }

        public boolean ok() {
            return written && confirmed;
        }

        @Override public String toString() {
            return "Result{written=" + written + ", confirmed=" + confirmed
                    + ", reported=" + reportedMode + ", detail=" + detail + '}';
        }
    }

    // ---------------------------------------------------------------------
    // 纯帧构造 / 解析（可在 JVM 单测里直接验证）
    // ---------------------------------------------------------------------

    /** 构造三态设置帧，14 字节。 */
    static byte[] buildSetFrame(int value) {
        if (value < MODE_OFF || value > MODE_FIXED) {
            throw new IllegalArgumentException("spatial value out of range: " + value);
        }
        byte[] frame = new byte[14];
        frame[0] = MAGIC;
        frame[1] = 0;
        frame[2] = (byte) (frame.length - 5);  // len 大端 0x0009
        frame[3] = 0;
        frame[4] = SERVICE;
        frame[5] = COMMAND;
        frame[6] = 0x01;
        frame[7] = 0x01;
        frame[8] = FEATURE;
        frame[9] = FIELD_MODE;
        frame[10] = 0x01;
        frame[11] = (byte) value;
        int crc = crc16Xmodem(frame, frame.length - 2);
        frame[12] = (byte) (crc >>> 8);
        frame[13] = (byte) crc;
        return frame;
    }

    /** 权威抓包的状态查询帧：5A000A002BB4010118020003009B3F。 */
    static byte[] buildQueryFrame() {
        return fromHex("5A000A002BB4010118020003009B3F");
    }

    /**
     * 从（可能拼接了多帧的）接收流里解析最后一次空间音频状态回报。
     * 返回 MODE_OFF / MODE_HEAD_TRACKING / MODE_FIXED，未读到返回 MODE_UNKNOWN。
     */
    static int parseState(byte[] stream) {
        if (stream == null) return MODE_UNKNOWN;
        int found = MODE_UNKNOWN;
        // 从 2 开始：允许 5A 00 ... 这样的帧头，也允许裸 TLV 流。
        for (int i = 2; i + STATE_PREFIX.length < stream.length; ++i) {
            boolean match = true;
            for (int j = 0; j < STATE_PREFIX.length; ++j) {
                if (stream[i + j] != STATE_PREFIX[j]) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            int mode = stream[i + STATE_PREFIX.length] & 0xFF;
            if (mode <= MODE_FIXED) found = mode;
        }
        return found;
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

    // ---------------------------------------------------------------------
    // 会话与收发
    // ---------------------------------------------------------------------

    /**
     * 写入并回读确认。先发设置帧；若 1.8 秒内没有匹配的状态回报，再发一次查询帧。
     * 只有读回的 mode 与目标一致才算 confirmed。
     */
    public static Result apply(BluetoothDevice device, int mode) {
        if (device == null) return new Result(false, false, MODE_UNKNOWN, "no_device");
        Session session = null;
        try {
            session = obtain(device);
            session.clearRx();
            byte[] frame = buildSetFrame(mode);
            session.write(frame);
            Log.w(TAG, "stage=spatial event=write mode=" + mode
                    + " frame=" + hex(frame) + " via=" + session.label);
            // 头部追踪需要第二个命令打开耳机端六轴 IMU 的头动采集（feature 0x0B）。
            // 只设 0x18=头部跟踪而不发这个，模式回读正确但没有头随动听感。
            // 在同一 SPP 会话紧接着写；固定/关闭时关掉头动采集以免空转耗电。
            byte[] motion = (mode == MODE_HEAD_TRACKING) ? HEAD_MOTION_ON : HEAD_MOTION_OFF;
            session.write(motion);
            Log.w(TAG, "stage=spatial event=head_motion mode=" + mode
                    + " frame=" + hex(motion) + " via=" + session.label);
            byte[] rx = session.waitForState(READ_WINDOW_MS);
            int reported = parseState(rx);
            if (reported == mode) {
                return new Result(true, true, reported, "confirmed via=" + session.label);
            }
            // 没等到写操作的回报：补一次查询，确认耳机当前真实状态。
            session.clearRx();
            session.write(buildQueryFrame());
            rx = session.waitForState(READ_WINDOW_MS);
            reported = parseState(rx);
            if (reported == mode) {
                return new Result(true, true, reported, "confirmed_after_query");
            }
            if (reported != MODE_UNKNOWN) {
                return new Result(true, false, reported,
                        "earbud_reports_" + label(reported) + "_not_" + label(mode));
            }
            return new Result(true, false, MODE_UNKNOWN, "no_state_readback");
        } catch (Exception error) {
            Log.w(TAG, "stage=spatial event=apply_error error=" + error.getClass().getSimpleName());
            if (session != null) drop(device);
            return new Result(false, false, MODE_UNKNOWN,
                    error.getClass().getSimpleName());
        }
    }

    /** 只查询耳机当前空间音频模式，不写入。 */
    public static Result query(BluetoothDevice device) {
        if (device == null) return new Result(false, false, MODE_UNKNOWN, "no_device");
        Session session = null;
        try {
            session = obtain(device);
            session.clearRx();
            session.write(buildQueryFrame());
            byte[] rx = session.waitForState(READ_WINDOW_MS);
            int reported = parseState(rx);
            if (reported == MODE_UNKNOWN) {
                return new Result(true, false, MODE_UNKNOWN, "no_state_readback");
            }
            return new Result(true, true, reported, "queried via=" + session.label);
        } catch (Exception error) {
            Log.w(TAG, "stage=spatial event=query_error error=" + error.getClass().getSimpleName());
            if (session != null) drop(device);
            return new Result(false, false, MODE_UNKNOWN,
                    error.getClass().getSimpleName());
        }
    }

    /** 关闭并移除某设备的常驻会话（切换设备 / 重连后调用）。 */
    public static synchronized void drop(BluetoothDevice device) {
        if (device == null) return;
        Session old = SESSIONS.remove(device.getAddress());
        if (old != null) old.close();
    }

    private static synchronized Session obtain(BluetoothDevice device) throws IOException {
        Session existing = SESSIONS.get(device.getAddress());
        if (existing != null && existing.alive()) return existing;
        if (existing != null) {
            existing.close();
            SESSIONS.remove(device.getAddress());
        }
        Exception last = null;
        // 与 HuaweiPods 一致：每个候选重试 2 次，RFCOMM 建链常因时序失败一次。
        for (Candidate candidate : candidates(device)) {
            for (int attempt = 0; attempt < 2; ++attempt) {
                BluetoothSocket socket = null;
                try {
                    socket = candidate.create();
                    socket.connect();
                    Session created = new Session(socket, candidate.label);
                    SESSIONS.put(device.getAddress(), created);
                    Log.w(TAG, "stage=spatial event=connected via=" + candidate.label
                            + " attempt=" + (attempt + 1));
                    return created;
                } catch (Exception error) {
                    last = error;
                    if (socket != null) {
                        try { socket.close(); } catch (IOException ignored) { }
                    }
                    if (attempt == 0) {
                        try { Thread.sleep(350); } catch (InterruptedException ignored) {
                            Thread.currentThread().interrupt();
                        }
                    }
                }
            }
        }
        throw new IOException(last == null ? "no_candidate" : last.getClass().getSimpleName());
    }

    private static List<Candidate> candidates(BluetoothDevice device) {
        List<Candidate> out = new ArrayList<>();
        out.add(new Candidate("secure-spp",
                () -> device.createRfcommSocketToServiceRecord(SPP_UUID)));
        out.add(new Candidate("insecure-spp",
                () -> device.createInsecureRfcommSocketToServiceRecord(SPP_UUID)));
        android.os.ParcelUuid[] uuids;
        try {
            uuids = device.getUuids();
        } catch (Throwable error) {
            uuids = null;
        }
        if (uuids != null) {
            for (android.os.ParcelUuid parcel : uuids) {
                if (parcel == null) continue;
                final UUID uuid = parcel.getUuid();
                if (SPP_UUID.equals(uuid) || isAudioService(uuid)) continue;
                out.add(new Candidate("sdp-secure-" + uuid,
                        () -> device.createRfcommSocketToServiceRecord(uuid)));
                out.add(new Candidate("sdp-insecure-" + uuid,
                        () -> device.createInsecureRfcommSocketToServiceRecord(uuid)));
            }
        }
        // 华为各代差异很大：Pro 3 / FreeClip 2 常用 1，5i 固定 16。
        for (int channel : new int[] {1, 16, 2, 3, 4, 5, 6, 7, 8}) {
            final int ch = channel;
            out.add(new Candidate("secure-channel-" + ch,
                    () -> hiddenChannelSocket(device, ch, true)));
            out.add(new Candidate("insecure-channel-" + ch,
                    () -> hiddenChannelSocket(device, ch, false)));
        }
        return out;
    }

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
        return AUDIO_SERVICE_IDS.contains(serviceId);
    }

    private static final java.util.Set<Integer> AUDIO_SERVICE_IDS = java.util.Set.of(
            0x1108, 0x110A, 0x110B, 0x110C, 0x110D, 0x110E, 0x110F,
            0x1112, 0x111E, 0x111F);

    private static BluetoothSocket hiddenChannelSocket(BluetoothDevice device, int channel,
                                                       boolean secure) throws Exception {
        String name = secure ? "createRfcommSocket" : "createInsecureRfcommSocket";
        Method method = device.getClass().getMethod(name, int.class);
        return (BluetoothSocket) method.invoke(device, channel);
    }

    /** 一条常驻 SPP 会话：一个后台读线程把收到的字节累积到缓冲区。 */
    private static final class Session {
        final BluetoothSocket socket;
        final OutputStream out;
        final ByteArrayOutputStream rx = new ByteArrayOutputStream();
        final Object lock = new Object();
        final String label;
        volatile boolean closed;

        Session(BluetoothSocket socket, String label) throws IOException {
            this.socket = socket;
            this.label = label;
            this.out = socket.getOutputStream();
            final InputStream in = socket.getInputStream();
            Thread reader = new Thread(() -> {
                byte[] buffer = new byte[4096];
                while (!closed) {
                    try {
                        int n = in.read(buffer);
                        if (n < 0) break;
                        synchronized (lock) {
                            rx.write(buffer, 0, n);
                            lock.notifyAll();
                        }
                    } catch (IOException error) {
                        break;
                    }
                }
            }, "spatial-spp-reader");
            reader.setDaemon(true);
            reader.start();
        }

        boolean alive() {
            return !closed && socket.isConnected();
        }

        void write(byte[] frame) throws IOException {
            out.write(frame);
            out.flush();
        }

        void clearRx() {
            synchronized (lock) {
                rx.reset();
            }
        }

        /** 等待出现可解析的空间音频状态帧，返回当前累积的接收流。 */
        byte[] waitForState(int timeoutMs) {
            long deadline = System.currentTimeMillis() + timeoutMs;
            synchronized (lock) {
                while (true) {
                    byte[] snapshot = rx.toByteArray();
                    if (parseState(snapshot) != MODE_UNKNOWN) return snapshot;
                    long left = deadline - System.currentTimeMillis();
                    if (left <= 0) return snapshot;
                    try {
                        lock.wait(left);
                    } catch (InterruptedException error) {
                        Thread.currentThread().interrupt();
                        return snapshot;
                    }
                }
            }
        }

        void close() {
            closed = true;
            synchronized (lock) {
                lock.notifyAll();
            }
            try { socket.close(); } catch (IOException ignored) { }
        }
    }

    // ---------------------------------------------------------------------
    // 设备发现与工具
    // ---------------------------------------------------------------------

    /** 从已配对设备里找第一台华为耳机；找不到返回 null。 */
    public static BluetoothDevice findHeadset(BluetoothAdapter adapter) {
        if (adapter == null) return null;
        try {
            for (BluetoothDevice device : adapter.getBondedDevices()) {
                String name = device.getName();
                if (name == null) continue;
                String lower = name.toLowerCase(Locale.ROOT);
                if (lower.contains("freebuds") || lower.contains("freeclip")
                        || lower.contains("huawei") || lower.contains("freearc")
                        || lower.contains("eyewear")) {
                    return device;
                }
            }
        } catch (SecurityException error) {
            Log.w(TAG, "stage=spatial event=bonded_denied");
        }
        return null;
    }

    public static String label(int mode) {
        switch (mode) {
            case MODE_HEAD_TRACKING: return "头部跟踪";
            case MODE_FIXED: return "固定";
            case MODE_OFF: return "关闭";
            default: return "未知";
        }
    }

    static String hex(byte[] bytes) {
        StringBuilder out = new StringBuilder(bytes.length * 2);
        final char[] digits = "0123456789ABCDEF".toCharArray();
        for (byte value : bytes) {
            out.append(digits[(value >>> 4) & 0xF]).append(digits[value & 0xF]);
        }
        return out.toString();
    }

    private static byte[] fromHex(String text) {
        byte[] out = new byte[text.length() / 2];
        for (int i = 0; i < out.length; ++i) {
            out[i] = (byte) Integer.parseInt(text.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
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
