package io.github.wxxsfxyzm.codecinjector.core;

import java.util.ArrayDeque;

/**
 * Head yaw from earbud orientation quaternions (sensor to world, world Z along gravity): Galaxy
 * Buds game rotation vectors, AirPods motion reports. The world-frame rotation since the reference
 * pose is q * conj(ref); its twist about world Z is the head heading, independent of how the sensor
 * is mounted, without pitch/roll leaking into it.
 * <p>
 * Recentering is adaptive, after Apple's "bleed to zero" centering (US 12,219,344), with the head
 * as the only reference (no source device motion):
 * <ul>
 *   <li>The head has <em>settled</em> when its average heading over the first and the second half
 *       of the last {@link #SETTLE_WINDOW_NS} differ by less than {@link #SETTLE_DRIFT}. A still
 *       head settles, and so does one moving around a direction (looking around, shaking it on one
 *       side): what counts is that the average stays put, not that the head does.</li>
 *   <li>While settled, forward (the bias) bleeds toward that average, at a rate that grows with
 *       the remaining offset ({@link #rate}): small offsets slowly, so that a slight tilt is not
 *       pulled away, large ones quickly.</li>
 *   <li>A heading more than {@link #TURN_EXIT} from the settled average is a new head turn: the
 *       bleed stops at once, until the head settles again.</li>
 *   <li>The head itself is always tracked directly; only forward moves. {@link #tick} advances the
 *       bleed between samples.</li>
 * </ul>
 * Output: positive yaw = head turned left (AOSP convention).
 * <p>
 * Pitch, when the head's forward axis in the sensor frame is known (per role: the Galaxy Buds'
 * two buds are mounted mirrored): the elevation of that axis
 * against gravity (positive = looking up). The axis is perpendicular to the measured turn axis (the
 * neck), so it is horizontal when the head is level: pitch is absolute, 0 for a level head (facing a
 * phone in the hand measured about -22 to -25 degrees on both AirPods and Galaxy Buds). It is not
 * recentered, so the stage stays level in the room; only a recentering glide rate limits it
 * together with the yaw.
 * <p>
 * A role whose world frame is not gravity aligned (measured: one Galaxy Buds role, whose nod axis is
 * 20 degrees off the horizontal) can use body axes instead ({@link #useBodyAxes}): the rotation since
 * the reference, in the sensor frame, is split into twists about the measured turn (neck) and nod
 * axes, which are fixed to the head. Its pitch is then relative and recentered with the yaw.
 * <p>
 * The sign of the world-Z twist depends on the earbud's frame ({@code yawSign}, set by a listening
 * check). The two Galaxy Buds' world frames are vertically opposite: the same head turn has opposite
 * twists depending on which bud reports (its role flag; the Buds manager also treats a role switch
 * as a reference change). The sign therefore also follows the role, and a role switch restarts the
 * reference.
 */
public final class HeadYaw {
    /** The averages of the two halves of this window are compared. */
    static final long SETTLE_WINDOW_NS = 2_000_000_000L;
    /** Largest difference between the two half-window averages of a settled head. */
    static final double SETTLE_DRIFT = Math.toRadians(6);
    /** A heading this far from the settled average is a new head turn: the bleed stops. */
    static final double TURN_EXIT = Math.toRadians(25);
    /** Bleed rate: {@link #SLOW_RATE} up to {@link #SMALL_OFFSET}, linear up to the fast rate. */
    static final double SMALL_OFFSET = Math.toRadians(5);
    static final double LARGE_OFFSET = Math.toRadians(45);
    static final double SLOW_RATE = Math.toRadians(4);
    static final double FAST_RATE = Math.toRadians(60);

    private static final class Sample {
        final long nanos;
        final double heading;
        final double elevation;

        Sample(long nanos, double heading, double elevation) {
            this.nanos = nanos;
            this.heading = heading;
            this.elevation = elevation;
        }
    }

    private final double yawSign;
    private final double[][] forward;
    // Per role: {up (turn left positive), right (look up positive)} in the sensor frame, or null.
    private final double[][][] bodyAxes = new double[2][][];
    private double pitchBias;
    private Boolean role;
    private double[] reference;
    // Recent headings (and elevations), each holding until the next one.
    private final ArrayDeque<Sample> window = new ArrayDeque<>();
    // Forward: the heading (and, with body axes, elevation) taken as straight ahead.
    private double bias;
    // The settled average forward bleeds toward, while settled.
    private boolean settled;
    private double settledHeading;
    private double settledElevation;
    // The latest sample, kept for ticks.
    private double heading;
    private double elevation;
    private double sign;
    private boolean bodyMode;
    private double output;
    private double pitchOutput;
    private long outputNanos;
    private boolean started;

    /**
     * Galaxy Buds: -1. AirPods: +1. {@code forwardRoleFalse} / {@code forwardRoleTrue}: head forward
     * in the sensor frame of the bud with that role, or null for yaw only.
     */
    public HeadYaw(double yawSign, double[] forwardRoleFalse, double[] forwardRoleTrue) {
        this.yawSign = yawSign;
        this.forward = new double[][] {unit(forwardRoleFalse), unit(forwardRoleTrue)};
    }

    /** Yaw only. */
    public HeadYaw(double yawSign) {
        this(yawSign, null, null);
    }

    /** Body axes for the role (unit-normalized): turn axis (left positive), nod axis (up positive). */
    public HeadYaw useBodyAxes(boolean role, double[] up, double[] right) {
        bodyAxes[role ? 1 : 0] = new double[][] {unit(up), unit(right)};
        return this;
    }

    private static double[] unit(double[] v) {
        if (v == null) return null;
        double n = Math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return new double[] {v[0] / n, v[1] / n, v[2] / n};
    }

    public void reset() {
        role = null;
        reference = null;
        window.clear();
        bias = 0;
        pitchBias = 0;
        settled = false;
        heading = 0;
        elevation = 0;
        output = 0;
        pitchOutput = 0;
        outputNanos = 0;
        started = false;
    }

    /** Returns the head yaw in radians for one sample from the bud with the given role. */
    public double update(double x, double y, double z, double w, boolean role, long nanos) {
        if (this.role == null || this.role != role) {
            reset();
            this.role = role;
        }
        double n = Math.sqrt(x * x + y * y + z * z + w * w);
        if (!(n > 0.5 && n < 1.5)) return output;
        double[] q = {x / n, y / n, z / n, w / n};
        double elevation = elevation(q);
        if (reference == null) {
            reference = q;
            outputNanos = nanos;
            started = true;
        }
        // R = q * conj(ref): rotation since the reference, expressed in the world frame.
        double bx = -reference[0], by = -reference[1], bz = -reference[2], bw = reference[3];
        double rz = q[3] * bz + q[0] * by - q[1] * bx + q[2] * bw;
        double rw = q[3] * bw - q[0] * bx - q[1] * by - q[2] * bz;
        double heading = wrap(2 * Math.atan2(rz, rw));
        double[][] body = bodyAxes[role ? 1 : 0];
        double sign = role ? -yawSign : yawSign;
        if (body != null) {
            // conj(ref) * q: rotation since the reference, in the sensor frame; twists about the
            // head-fixed axes.
            double[] b = multiply(new double[] {-reference[0], -reference[1], -reference[2],
                    reference[3]}, q);
            heading = twist(b, body[0]);
            elevation = twist(b, body[1]);
            sign = 1;
        }

        this.heading = heading;
        this.elevation = elevation;
        this.sign = sign;
        this.bodyMode = body != null;
        // Bleed up to this sample at the previous settled state, then decide anew.
        bleed(nanos);
        window.addLast(new Sample(nanos, heading, elevation));
        settle(nanos);
        return present();
    }

    /** Advances the bleed to {@code nanos} without a new sample. */
    public double tick(long nanos) {
        if (!started) return output;
        bleed(nanos);
        return present();
    }

    /** Whether forward is still moving (call {@link #tick} until it is not). */
    public boolean gliding() {
        return settled && (Math.abs(wrap(settledHeading - bias)) > CAUGHT_UP
                || (bodyMode && Math.abs(settledElevation - pitchBias) > CAUGHT_UP));
    }

    public double yaw() {
        return output;
    }

    /** Head pitch in radians (0 without a forward axis). */
    public double pitch() {
        return pitchOutput;
    }

    private static final double CAUGHT_UP = Math.toRadians(0.05);

    /** The head relative to forward. */
    private double present() {
        output = sign * wrap(heading - bias);
        pitchOutput = bodyMode ? wrap(elevation - pitchBias) : elevation;
        return output;
    }

    /** Bleed rate for the remaining offset (radians per second). */
    static double rate(double offset) {
        double a = Math.abs(offset);
        if (a <= SMALL_OFFSET) return SLOW_RATE;
        if (a >= LARGE_OFFSET) return FAST_RATE;
        return SLOW_RATE + (FAST_RATE - SLOW_RATE) * (a - SMALL_OFFSET) / (LARGE_OFFSET - SMALL_OFFSET);
    }

    /** Moves forward toward the settled average, for the time since the last bleed. */
    private void bleed(long nanos) {
        double dt = Math.max(0, (nanos - outputNanos) / 1e9);
        outputNanos = Math.max(outputNanos, nanos);
        if (!settled || dt == 0) return;
        bias = step(bias, settledHeading, dt, true);
        if (bodyMode) pitchBias = step(pitchBias, settledElevation, dt, false);
    }

    private static double step(double from, double to, double dt, boolean circular) {
        double diff = circular ? wrap(to - from) : to - from;
        double move = rate(diff) * dt;
        if (Math.abs(diff) <= move) return to;
        double next = from + Math.copySign(move, diff);
        return circular ? wrap(next) : next;
    }

    /**
     * Decides from the recent headings whether the head has settled, and where. A heading far from
     * the settled average stops the bleed at once.
     */
    private void settle(long nanos) {
        long start = nanos - SETTLE_WINDOW_NS;
        // Keep the newest sample at or before the window start: it holds into the window.
        while (window.size() > 1) {
            java.util.Iterator<Sample> it = window.iterator();
            it.next();
            if (it.next().nanos <= start) window.removeFirst(); else break;
        }
        if (settled && Math.abs(wrap(heading - settledHeading)) > TURN_EXIT) settled = false;
        if (window.peekFirst().nanos > start) return;  // not a whole window of history yet
        long middle = nanos - SETTLE_WINDOW_NS / 2;
        double[] first = average(start, middle);
        double[] second = average(middle, nanos);
        if (Math.abs(first[0] - second[0]) >= SETTLE_DRIFT) {
            settled = false;
            return;
        }
        double[] all = average(start, nanos);
        if (Math.abs(wrap(heading - all[0])) > TURN_EXIT) {
            settled = false;
            return;
        }
        settled = true;
        settledHeading = wrap(all[0]);
        settledElevation = all[1];
    }

    /**
     * Time-weighted average heading (unwrapped around the latest one) and elevation over
     * [{@code from}, {@code to}], each sample holding until the next.
     */
    private double[] average(long from, long to) {
        double sumHeading = 0;
        double sumElevation = 0;
        double total = 0;
        Sample[] samples = window.toArray(new Sample[0]);
        for (int i = 0; i < samples.length; i++) {
            long begin = Math.max(from, samples[i].nanos);
            long end = Math.min(to, i + 1 < samples.length ? samples[i + 1].nanos : to);
            if (end <= begin) continue;
            double weight = end - begin;
            sumHeading += weight * (heading + wrap(samples[i].heading - heading));
            sumElevation += weight * samples[i].elevation;
            total += weight;
        }
        if (total == 0) return new double[] {heading, elevation};
        return new double[] {sumHeading / total, sumElevation / total};
    }

    private static double[] multiply(double[] a, double[] b) {
        return new double[] {
            a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    }

    /** Twist angle of rotation {@code r} about the unit axis {@code a} (swing-twist split). */
    private static double twist(double[] r, double[] a) {
        double s = r[3] < 0 ? -1 : 1;
        return wrap(2 * Math.atan2(s * (r[0] * a[0] + r[1] * a[1] + r[2] * a[2]), s * r[3]));
    }

    /** Elevation of the forward axis rotated into the world frame (z up). */
    private double elevation(double[] q) {
        double[] forward = this.forward[role != null && role ? 1 : 0];
        if (forward == null) return 0;
        // z component of q * v * conj(q).
        double x = q[0], y = q[1], z = q[2], w = q[3];
        double vz = 2 * (x * z - w * y) * forward[0] + 2 * (y * z + w * x) * forward[1]
                + (1 - 2 * (x * x + y * y)) * forward[2];
        return Math.asin(Math.max(-1, Math.min(1, vz)));
    }

    private static double wrap(double a) {
        while (a > Math.PI) a -= 2 * Math.PI;
        while (a < -Math.PI) a += 2 * Math.PI;
        return a;
    }
}
