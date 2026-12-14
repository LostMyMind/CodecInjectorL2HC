#!/usr/bin/env python3
"""Replace libl2hcV2.so inside an existing debug APK and re-sign it.

All paths are machine-independent: ROOT is derived from the script location,
the Android SDK / JDK come from standard environment variables, and the
cleanroom checkout is configurable via CLEANROOM_ROOT (mirrors
scripts/host-tests.sh). SOURCES can be edited to package any built .so files.

Environment:
  ANDROID_HOME / ANDROID_SDK_ROOT  SDK dir containing build-tools (required)
  JAVA_HOME                       JDK whose bin/java runs apksigner (required)
  CLEANROOM_ROOT                  cleanroom checkout (default: ../l2hc-android-cleanroom)
  BUILD_TOOLS_VERSION             build-tools version (default: newest installed)
"""
import hashlib
import os
import subprocess
import zipfile

ROOT = os.environ.get("CODEC_INJECTOR_ROOT") or os.path.dirname(
    os.path.dirname(os.path.abspath(__file__)))
CLEANROOM = os.environ.get("CLEANROOM_ROOT") or os.path.join(
    os.path.dirname(ROOT), "l2hc-android-cleanroom")
BASE_APK = os.path.join(ROOT, "app/build/outputs/apk/debug/app-debug.apk")
OUT_DIR = os.path.join(ROOT, "app/build/outputs/apk/debug")
SOURCES = {
    "auto-ch0idx-b24": os.path.join(CLEANROOM, ".cache/analysis/libl2hc_auto_ch0idx_b24.so"),
    "auto-ch0idx-b13": os.path.join(CLEANROOM, ".cache/analysis/libl2hc_auto_ch0idx_b13.so"),
    "auto-idxfree": os.path.join(CLEANROOM, ".cache/analysis/libl2hc_auto_idxfree.so"),
}
ENTRY = "lib/arm64-v8a/libl2hcV2.so"

sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
java_home = os.environ.get("JAVA_HOME")
if not sdk or not java_home:
    raise SystemExit("set ANDROID_HOME (or ANDROID_SDK_ROOT) and JAVA_HOME before running")
build_tools = os.path.join(sdk, "build-tools")
version = os.environ.get("BUILD_TOOLS_VERSION")
if not version:
    versions = [v for v in os.listdir(build_tools)
                if os.path.isdir(os.path.join(build_tools, v))]
    if not versions:
        raise SystemExit(f"no build-tools found under {build_tools}")
    version = sorted(versions)[-1]
java = os.path.join(java_home, "bin", "java.exe" if os.name == "nt" else "java")
apksigner = os.path.join(build_tools, version, "lib", "apksigner.jar")
zipalign = os.path.join(build_tools, version, "zipalign.exe" if os.name == "nt" else "zipalign")
KS_PROPS = os.path.join(ROOT, "keystore.properties")

props = {}
for line in open(KS_PROPS, encoding="utf-8"):
    if "=" in line:
        k, v = line.strip().split("=", 1)
        props[k] = v
ks_path = os.path.join(ROOT, props["storeFile"])

def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

for tag, so_path in SOURCES.items():
    raw = os.path.join(OUT_DIR, f"app-l2hc-{tag}-raw.apk")
    aligned = os.path.join(OUT_DIR, f"app-l2hc-{tag}-aligned.apk")
    signed = os.path.join(OUT_DIR, f"app-l2hc-{tag}.apk")
    with open(so_path, "rb") as f:
        so = f.read()
    with zipfile.ZipFile(BASE_APK, "r") as zin, zipfile.ZipFile(raw, "w") as zout:
        for info in zin.infolist():
            data = so if info.filename == ENTRY else zin.read(info.filename)
            zout.writestr(info, data)
    subprocess.run([zipalign, "-f", "-p", "4", raw, aligned], check=True)
    subprocess.run([
        java, "-jar", apksigner, "sign",
        "--ks", ks_path,
        "--ks-key-alias", props["keyAlias"],
        "--ks-pass", "pass:" + props["storePassword"],
        "--key-pass", "pass:" + props["keyPassword"],
        "--v1-signing-enabled", "true",
        "--v2-signing-enabled", "true",
        "--v3-signing-enabled", "true",
        "--out", signed, aligned,
    ], check=True)
    verify = subprocess.run([java, "-jar", apksigner, "verify", "--verbose", "--min-sdk-version", "37", signed], text=True, capture_output=True)
    ok = "Verifies" in verify.stdout or verify.returncode == 0
    print(f"{tag}: {signed} size={os.path.getsize(signed)} md5={md5(signed)} verify={ok} so_md5={md5(so_path)}")
    if not ok:
        print(verify.stdout[-2000:])
        print(verify.stderr[-2000:])
        raise SystemExit(2)
