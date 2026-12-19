// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector.spatial;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;

import org.junit.Test;

/** 华为空间音频 SPP 帧的字节级回归测试，向量来自社区抓包与实机验证。 */
public class HuaweiSpatialTest {
    private static String hex(byte[] bytes) {
        return HuaweiSpatial.hex(bytes);
    }

    @Test public void crcMatchesCommunityQueryFrame() {
        // 社区抓包 5A000A002BB4010118020003009B3F 的 CRC 是 0x9B3F。
        byte[] query = new byte[] {
                0x5A, 0x00, 0x0A, 0x00, 0x2B, (byte) 0xB4,
                0x01, 0x01, 0x18, 0x02, 0x00, 0x03, 0x00,
                (byte) 0x9B, 0x3F};
        assertEquals(0x9B3F, HuaweiSpatial.crc16Xmodem(query, query.length - 2));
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

    @Test public void setFrameShape() {
        byte[] frame = HuaweiSpatial.buildSetFrame(1);
        assertEquals(14, frame.length);
        assertEquals(0x5A, frame[0] & 0xFF);   // magic
        assertEquals(0, frame[1] & 0xFF);      // reserved
        assertEquals(9, frame[2] & 0xFF);      // len low
        assertEquals(0, frame[3] & 0xFF);      // len high
        assertEquals(0x2B, frame[4] & 0xFF);   // service
        assertEquals(0xB4, frame[5] & 0xFF);   // command
        assertEquals(0x18, frame[8] & 0xFF);   // feature
        assertEquals(0x02, frame[9] & 0xFF);   // field
        assertEquals(1, frame[11] & 0xFF);     // value
        // CRC 大端，覆盖前 12 字节。
        int crc = HuaweiSpatial.crc16Xmodem(frame, 12);
        assertEquals((crc >>> 8) & 0xFF, frame[12] & 0xFF);
        assertEquals(crc & 0xFF, frame[13] & 0xFF);
    }

    @Test(expected = IllegalArgumentException.class)
    public void rejectsOutOfRange() {
        HuaweiSpatial.buildSetFrame(3);
    }
}
