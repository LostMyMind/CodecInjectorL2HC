package android.app;

/** Stub of the hidden framework class; only the members the module uses. */
public final class ActivityThread {
    private ActivityThread() {
        throw new RuntimeException("Stub!");
    }

    public static ActivityThread currentActivityThread() {
        throw new RuntimeException("Stub!");
    }

    public static Application currentApplication() {
        throw new RuntimeException("Stub!");
    }

    public Application getApplication() {
        throw new RuntimeException("Stub!");
    }

    // getSystemContext() is deliberately not declared: it returns the package-private
    // android.app.ContextImpl, which code outside the framework may not reference
    // (IllegalAccessError). Callers invoke it reflectively and keep the result as a Context.
}
