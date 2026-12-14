package android.media;

/** System API (compile-time declaration only; the framework's class is used at runtime). */
public final class AudioDeviceAttributes implements android.os.Parcelable {
    public static final int ROLE_INPUT = 1;
    public static final int ROLE_OUTPUT = 2;

    public AudioDeviceAttributes(int role, int type, String address) {
        throw new RuntimeException("Stub!");
    }

    @Override public int describeContents() {
        throw new RuntimeException("Stub!");
    }

    @Override public void writeToParcel(android.os.Parcel dest, int flags) {
        throw new RuntimeException("Stub!");
    }
}
