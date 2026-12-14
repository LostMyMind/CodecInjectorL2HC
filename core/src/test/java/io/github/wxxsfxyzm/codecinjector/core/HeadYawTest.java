package io.github.wxxsfxyzm.codecinjector.core;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import org.junit.Test;

public class HeadYawTest {
    private static final double EPS = Math.toRadians(0.05);
    // A real BudGrv sample (x, y, z, w), normalized below.
    private static final double[] REF = normalize(new double[] {0.6308, -0.6791, -0.3751, 0.0});

    private static double[] normalize(double[] q) {
        double n = Math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        return new double[] {q[0] / n, q[1] / n, q[2] / n, q[3] / n};
    }

    private static double[] mul(double[] a, double[] b) {
        return new double[] {
            a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    }

    private static double[] axis(double x, double y, double z, double deg) {
        double h = Math.toRadians(deg) / 2, s = Math.sin(h);
        return new double[] {x * s, y * s, z * s, Math.cos(h)};
    }

    /** Yaw after turning from REF to q, 1 ns later (no drift correction). */
    private static double measure(double[] q, boolean role) {
        HeadYaw yaw = new HeadYaw(-1.0);
        yaw.update(REF[0], REF[1], REF[2], REF[3], role, 0);
        return yaw.update(q[0], q[1], q[2], q[3], role, 1);
    }

    @Test public void worldYawMapsToAospSign() {
        // Twist +30 about world Z = head turned right for role false (listening check), so -30.
        assertEquals(Math.toRadians(-30), measure(mul(axis(0, 0, 1, 30), REF), false), EPS);
        assertEquals(Math.toRadians(75), measure(mul(axis(0, 0, 1, -75), REF), false), EPS);
    }

    @Test public void otherRoleHasOppositeSign() {
        assertEquals(Math.toRadians(30), measure(mul(axis(0, 0, 1, 30), REF), true), EPS);
    }

    @Test public void pitchAndRollDoNotLeak() {
        assertEquals(Math.toRadians(-30),
                measure(mul(axis(1, 0, 0, 40), mul(axis(0, 0, 1, 30), REF)), false), EPS);
        assertEquals(0, measure(mul(axis(0, 1, 0, -25), REF), false), EPS);
    }

    @Test public void roleSwitchRestartsReference() {
        HeadYaw yaw = new HeadYaw(-1.0);
        double[] turned = mul(axis(0, 0, 1, 40), REF);
        yaw.update(REF[0], REF[1], REF[2], REF[3], false, 0);
        assertEquals(Math.toRadians(-40), yaw.update(turned[0], turned[1], turned[2], turned[3], false, 1), EPS);
        // The other bud starts reporting: its first sample becomes the new reference.
        assertEquals(0, yaw.update(turned[0], turned[1], turned[2], turned[3], true, 2), EPS);
        // Back to REF is a world twist of -40 degrees; this role maps it with the opposite sign.
        assertEquals(Math.toRadians(-40), yaw.update(REF[0], REF[1], REF[2], REF[3], true, 3), EPS);
    }

    /** Feeds a world-yaw angle (degrees, twist about world Z from REF) at {@code hz}. */
    private static final class Head {
        final HeadYaw yaw = new HeadYaw(-1.0);
        long t;
        double last;

        Head() {
            yaw.update(REF[0], REF[1], REF[2], REF[3], false, 0);
        }

        double hold(double deg, double seconds) {
            return hold(deg, seconds, 32);
        }

        double hold(double deg, double seconds, int hz) {
            double[] q = mul(axis(0, 0, 1, deg), REF);
            for (int i = 0; i < Math.round(seconds * hz); i++) {
                t += 1_000_000_000L / hz;
                last = yaw.update(q[0], q[1], q[2], q[3], false, t);
            }
            return Math.toDegrees(last);
        }

        /** Advances a glide between samples, as HeadTracker does. */
        double tick(double seconds) {
            t += (long) (seconds * 1e9);
            last = yaw.tick(t);
            return Math.toDegrees(last);
        }
    }

    @Test public void stillHeadRecentersAfterTheWindow() {
        Head head = new Head();
        // World twist +40 is -40 in the output convention for this role.
        assertEquals(-40, head.hold(40, 1.9), 0.5);   // not a whole window yet
        double bleeding = head.hold(40, 0.4);         // settled: forward bleeds toward 40
        assertTrue("bleeding: " + bleeding, bleeding > -40 && bleeding < -15);
        // The last few degrees bleed slowly (no visible jump at the end).
        assertEquals(0, head.hold(40, 3), 0.5);
        // The new direction is forward: turning back reads as a turn the other way.
        assertEquals(40, head.hold(0, 0.5), 0.5);
    }

    @Test public void shakingAroundADirectionRecenters() {
        // Looking around on the right: the average stays at 40 although the head never rests.
        Head head = new Head();
        for (int i = 0; i < 20; i++) head.hold(i % 2 == 0 ? 30 : 50, 0.25);
        assertEquals(0, head.hold(40, 0.05), 1.5);
    }

    @Test public void steadyTurningNeverRecenters() {
        Head head = new Head();
        double deg = 0;
        for (int i = 0; i < 32 * 8; i++) {        // 20 degrees per second for 8 s
            deg = 20.0 * i / 32;
            head.hold(deg, 1.0 / 32);
        }
        assertEquals(-deg, head.hold(deg, 1.0 / 32), 0.5);
    }

    @Test public void backAndForthAroundForwardKeepsForward() {
        Head head = new Head();
        double deg = 0;
        for (int i = 0; i < 60; i++) {           // a minute of turning 45 degrees each way
            deg = (i % 2 == 0) ? 45 : -45;
            head.hold(deg, 1);
        }
        assertEquals(-deg, head.hold(deg, 0.1), 3);
    }

    @Test public void aNewTurnStopsTheBleedAtOnce() {
        Head head = new Head();
        head.hold(60, 2.2);                       // settled, forward is moving toward 60
        double moved = 60 + head.hold(60, 0.05);  // how far forward got
        assertTrue("moved " + moved, moved > 5 && moved < 50);
        double turned = head.hold(-30, 0.1);      // turning to the other side
        // The bleed stopped: the output follows the head only.
        assertEquals(turned, head.hold(-30, 0.8), 0.01);
        // Output = -(head - forward): forward kept the offset it had reached, plus the one sample
        // period (1/32 s at up to 60 degrees/s) before the turn was seen.
        assertEquals(30 + moved, turned, 2.5);
    }

    @Test public void smallOffsetsBleedSlowlyLargeOnesFast() {
        Head small = new Head();
        small.hold(8, 2.0);
        double smallMoved = 8 + small.hold(8, 0.5);
        Head large = new Head();
        large.hold(70, 2.0);
        double largeMoved = 70 + large.hold(70, 0.5);
        assertTrue("small " + smallMoved, smallMoved > 0.5 && smallMoved < 5);
        assertTrue("large " + largeMoved, largeMoved > 20);
        // A slight offset is still taken up in the end.
        assertEquals(0, small.hold(8, 4), 0.5);
    }

    @Test public void ticksBleedBetweenSlowSamples() {
        // The buds report at about 1 Hz while the head is still: ticks keep the bleed smooth.
        Head head = new Head();
        head.hold(25, 1);
        head.hold(25, 2, 1);                      // the slow samples settle the head
        assertTrue(head.yaw.gliding());
        double previous = Math.toDegrees(head.yaw.yaw());
        for (int i = 0; i < 200 && head.yaw.gliding(); i++) {
            double now = head.tick(0.02);
            assertTrue("smooth: " + previous + " -> " + now, Math.abs(now - previous) < 1.3);
            previous = now;
        }
        assertEquals(0, previous, 0.5);
    }

    @Test public void headIsTrackedDirectlyDuringTheBleed() {
        Head head = new Head();
        head.hold(40, 2.3);                       // bleeding
        double before = head.hold(40, 1.0 / 32);
        double after = head.hold(45, 1.0 / 32);   // a 5 degree turn within one sample
        // Output = head minus forward: the turn shows in full (forward moved only a little).
        assertEquals(-5, after - before, 2.5);
    }

    @Test public void noddingWhileFacingADirectionStillRecenters() {
        Head head = new Head();
        double[] up = mul(axis(0, 1, 0, 30), mul(axis(0, 0, 1, 40), REF));
        double[] level = mul(axis(0, 0, 1, 40), REF);
        for (int i = 0; i < 10; i++) {
            double[] q = (i % 2 == 0) ? up : level;
            for (int k = 0; k < 32; k++) {
                head.t += 1_000_000_000L / 32;
                head.last = head.yaw.update(q[0], q[1], q[2], q[3], false, head.t);
            }
        }
        assertEquals(0, Math.toDegrees(head.last), 1.0);
    }

    @Test public void rateGrowsWithTheOffset() {
        assertEquals(HeadYaw.SLOW_RATE, HeadYaw.rate(Math.toRadians(2)), 1e-9);
        assertEquals(HeadYaw.FAST_RATE, HeadYaw.rate(Math.toRadians(90)), 1e-9);
        double mid = HeadYaw.rate(Math.toRadians(25));
        assertTrue(mid > HeadYaw.SLOW_RATE && mid < HeadYaw.FAST_RATE);
        assertEquals(mid, HeadYaw.rate(Math.toRadians(-25)), 1e-9);
    }

    // Pitch: a sensor whose forward axis is +x, starting level (identity orientation, world z up).
    private static final double[] FWD = {1, 0, 0};

    @Test public void pitchIsTheElevationOfForward() {
        HeadYaw yaw = new HeadYaw(+1.0, FWD, null);
        double[] level = {0, 0, 0, 1};
        yaw.update(level[0], level[1], level[2], level[3], false, 0);
        // Looking up 20 degrees: forward (+x) rotates toward +z, a rotation of -20 about y.
        double[] up = axis(0, 1, 0, -20);
        yaw.update(up[0], up[1], up[2], up[3], false, 1);
        assertEquals(Math.toRadians(20), yaw.pitch(), EPS);
        // Turning the head does not change the pitch.
        double[] turned = mul(axis(0, 0, 1, 50), up);
        yaw.update(turned[0], turned[1], turned[2], turned[3], false, 2);
        assertEquals(Math.toRadians(20), yaw.pitch(), EPS);
        assertEquals(Math.toRadians(50), yaw.yaw(), EPS);
    }

    @Test public void roleWithoutForwardAxisHasNoPitch() {
        HeadYaw yaw = new HeadYaw(-1.0, null, FWD);
        double[] up = axis(0, 1, 0, -20);
        yaw.update(0, 0, 0, 1, false, 0);
        yaw.update(up[0], up[1], up[2], up[3], false, 1);
        assertEquals(0, yaw.pitch(), 0);
        yaw.update(0, 0, 0, 1, true, 2);
        yaw.update(up[0], up[1], up[2], up[3], true, 3);
        assertEquals(Math.toRadians(20), yaw.pitch(), EPS);
    }

    @Test public void pitchIsAbsoluteAndNotRecentered() {
        HeadYaw yaw = new HeadYaw(+1.0, FWD, null);
        double[] down = axis(0, 1, 0, 30);       // looking down 30 degrees (at the phone)
        yaw.update(0, 0, 0, 1, false, 0);
        long t = 0;
        for (int i = 0; i < 32 * 5; i++) yaw.update(down[0], down[1], down[2], down[3], false, t += 31_250_000L);
        assertEquals(Math.toRadians(-30), yaw.pitch(), EPS);
        for (int i = 0; i < 32 * 3; i++) yaw.update(down[0], down[1], down[2], down[3], false, t += 31_250_000L);
        assertEquals(Math.toRadians(-30), yaw.pitch(), EPS);  // settled for seconds: still 30 below level
    }

    @Test public void bodyAxesSeparateTurnAndNod() {
        // Sensor axes: turn (neck) about +x, nod (look up) about +z; the world frame is tilted.
        HeadYaw yaw = new HeadYaw(-1.0).useBodyAxes(false, new double[] {1, 0, 0},
                new double[] {0, 0, 1});
        double[] tilt = axis(0, 1, 0, 25);       // the tilted world: any constant offset
        yaw.update(tilt[0], tilt[1], tilt[2], tilt[3], false, 0);
        double[] up = mul(tilt, axis(0, 0, 1, 40));  // body-frame nod of 40 degrees
        yaw.update(up[0], up[1], up[2], up[3], false, 1);
        assertEquals(0, yaw.yaw(), EPS);
        assertEquals(Math.toRadians(40), yaw.pitch(), EPS);
        double[] left = mul(tilt, axis(1, 0, 0, 30));
        yaw.update(left[0], left[1], left[2], left[3], false, 2);
        assertEquals(Math.toRadians(30), yaw.yaw(), EPS);
        assertEquals(0, yaw.pitch(), EPS);
    }
}
