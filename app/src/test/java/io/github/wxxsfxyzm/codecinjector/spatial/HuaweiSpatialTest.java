// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector.spatial;

import static org.junit.Assert.assertEquals;

import org.junit.Test;

/**
 * 华为空间音频 SPP 帧的字节级回归测试。
 *
 * <p>三态向量与 HuaweiPods 开源实现中的抓包常量逐字节一致；
 * 状态回报向量来自其 SPATIAL_AUDIO_RESPONSE_PREFIX + mode 布局。
 */
public class HuaweiSpatialTest {
    private static String hex(byte[] bytes) {
        return HuaweiSpatial.hex(bytes);
    }

    private static byte[] fromHex(String text) {
        byte[] out = new byte[text.length() / 2];
        for (int i = 0; i < out.length; ++i) {
            out[i] = (byte) Integer.parseInt(text.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
    }

    @Test public void crcMatchesCommunityQueryFrame() {
        // 5A000A002BB4010118020003009B3F 的 CRC 是 0x9B3F。
        byte[] query = fromHex("5A000A002BB4010118020003009B3F");
        assertEquals(0x9B3F, HuaweiSpatial.crc16Xmodem(query, query.length - 2));
    }

    @Test public void queryFrameIsAuthoritativeCapture() {
        assertEquals("5A000A002BB4010118020003009B3F",
                hex(HuaweiSpatial.buildQueryFrame()));
    }

    @Test public void setFrameOff() {
        assertEquals("5A0009002BB401011802010060ED", hex(HuaweiSpatial.buildSetFrame(0)));
    }

    @Test public void setFrameHeadTracking() {
        assertEquals("5A0009002BB401011802010170CC", hex(HuaweiSpatial.buildSetFrame(1)));
    }

    @Test public void setFrameFixed() {
        assertEquals("5A0009002BB401011802010240AF", hex(HuaweiSpatial.buildSetFrame(2)));
    }

    @Test public void headMotionFramesMatchCapture() {
        // 头动采集（feature 0x0B）是头部追踪必需的第二个命令，
        // 向量来自 HuaweiPods 抓包，CRC 已逐字节校验。
        assertEquals("5A0009002BB401010B020101F0B7",
                hex(HuaweiSpatial.HEAD_MOTION_ON));
        assertEquals("5A0009002BB401010B020100E096",
                hex(HuaweiSpatial.HEAD_MOTION_OFF));
    }

    @Test public void headMotionFrameCrcIsValid() {
        for (byte[] frame : new byte[][] {
                HuaweiSpatial.HEAD_MOTION_ON, HuaweiSpatial.HEAD_MOTION_OFF}) {
            assertEquals(14, frame.length);
            assertEquals(0x0B, frame[8] & 0xFF);  // feature = 头动控制
            assertEquals(0x02, frame[9] & 0xFF);  // field = 开关
            int crc = HuaweiSpatial.crc16Xmodem(frame, 12);
            assertEquals((crc >>> 8) & 0xFF, frame[12] & 0xFF);
            assertEquals(crc & 0xFF, frame[13] & 0xFF);
        }
    }

    @Test public void setFrameShape() {
        byte[] frame = HuaweiSpatial.buildSetFrame(1);
        assertEquals(14, frame.length);
        assertEquals(0x5A, frame[0] & 0xFF);
        assertEquals(0, frame[1] & 0xFF);
        assertEquals(9, frame[2] & 0xFF);
        assertEquals(0, frame[3] & 0xFF);
        assertEquals(0x2B, frame[4] & 0xFF);
        assertEquals(0xB4, frame[5] & 0xFF);
        assertEquals(0x18, frame[8] & 0xFF);
        assertEquals(0x02, frame[9] & 0xFF);
        assertEquals(1, frame[11] & 0xFF);
        int crc = HuaweiSpatial.crc16Xmodem(frame, 12);
        assertEquals((crc >>> 8) & 0xFF, frame[12] & 0xFF);
        assertEquals(crc & 0xFF, frame[13] & 0xFF);
    }

    @Test public void parsesStateReadback() {
        // 状态回报布局：5A 00 0A 00 2B B4 01 01 18 02 01 [mode] ... [crc]
        for (int mode = 0; mode <= 2; ++mode) {
            byte[] frame = new byte[] {
                    0x5A, 0x00, 0x0A, 0x00, 0x2B, (byte) 0xB4,
                    0x01, 0x01, 0x18, 0x02, 0x01, (byte) mode,
                    0x00, 0x00, 0x00, 0x00};
            assertEquals("mode=" + mode, mode, HuaweiSpatial.parseState(frame));
        }
    }

    @Test public void parsesLastStateInConcatenatedStream() {
        byte[] stream = fromHex("5A000A002BB401011802010000000000"
                + "5A000A002BB401011802010200000000");
        assertEquals(HuaweiSpatial.MODE_FIXED, HuaweiSpatial.parseState(stream));
    }

    @Test public void unknownStateWhenNoReadback() {
        assertEquals(HuaweiSpatial.MODE_UNKNOWN,
                HuaweiSpatial.parseState(fromHex("5A00060001080000000000")));
        assertEquals(HuaweiSpatial.MODE_UNKNOWN, HuaweiSpatial.parseState(null));
    }

    @Test(expected = IllegalArgumentException.class)
    public void rejectsOutOfRange() {
        HuaweiSpatial.buildSetFrame(3);
    }
}
