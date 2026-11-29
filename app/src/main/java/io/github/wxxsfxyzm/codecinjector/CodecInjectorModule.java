package io.github.wxxsfxyzm.codecinjector;

import io.github.libxposed.api.XposedModule;
import io.github.libxposed.api.XposedModuleInterface;
import io.github.wxxsfxyzm.codecinjector.aeld.AeldFeature;
import io.github.wxxsfxyzm.codecinjector.core.PortRuntime;
import io.github.wxxsfxyzm.codecinjector.core.SystemEffectLink;
import io.github.wxxsfxyzm.codecinjector.ssc.SscFeature;
import java.util.List;

/** LSPosed entry: the core with the codec modules this build includes. */
public final class CodecInjectorModule extends XposedModule {
    private final PortRuntime runtime =
            new PortRuntime(this, "codecinjector", List.of(new SscFeature(), new AeldFeature()));

    @Override public void onModuleLoaded(XposedModuleInterface.ModuleLoadedParam param) {
        runtime.onModuleLoaded(param);
    }

    @Override public void onPackageReady(XposedModuleInterface.PackageReadyParam param) {
        runtime.onPackageReady(param);
    }

    @Override public void onSystemServerStarting(XposedModuleInterface.SystemServerStartingParam param) {
        try {
            SystemEffectLink.startInSystemServer();
        } catch (Throwable error) {  // never take system server down
            android.util.Log.e("CodecInjector", "stage=effect_link start_failed " + error);
        }
    }
}
