#!/usr/bin/env bash
# =============================================================================
# build-g.sh — CodecInjector 自包含构建脚本
#
# 目标：Gradle 缓存 / JVM 临时目录 / 代理配置全部留在 G 盘；
#       不改系统级 TEMP/TMP，不改全局 ~/.gradle/gradle.properties。
#
# 用法：bash G:/CodecInjector/build-g.sh [gradle task...]
#       默认 task = :app:assembleDebug
#       核对配置而不构建：BUILD_G_DRY_RUN=1 bash G:/CodecInjector/build-g.sh
# 产物：app/build/outputs/apk/debug/app-debug.apk
# =============================================================================
set -euo pipefail

# --- 1. 路径：由脚本自身位置推导，拷到任意位置都能用 ---
ROOT_POSIX="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cygpath -m "$ROOT_POSIX")"          # Java 认 G:/xxx，不认 /g/xxx
TOOLS="G:/L2HC/work/tools"
JAVA_HOME_DIR="$TOOLS/jdk21/jdk-21.0.13.1+2"
GRADLE_BIN="$TOOLS/gradle-9.9.2-extract/gradle-9.9.2/bin/gradle"
GRADLE_USER_HOME_DIR="$ROOT/.gradle-home"
CACHE_DIR="$ROOT/.cache"
TMP_DIR="$CACHE_DIR/tmp"
INIT_SCRIPT="$CACHE_DIR/proxy-init-build-g.gradle"

# --- 2. 代理：从 $HTTP_PROXY 动态取端口（项目约定：不写死） ---
PROXY_URL="${HTTP_PROXY:-${http_proxy:-}}"
if [[ -z "$PROXY_URL" ]]; then
  echo "[build-g] WARN: HTTP_PROXY 未设置；若依赖未缓存，构建会卡在下载" >&2
  printf '%s\n' '// 由 build-g.sh 生成：无 HTTP_PROXY，未设置代理' > "$INIT_SCRIPT"
  PROXY_HOST="(none)"
  PROXY_PORT="(none)"
else
  PROXY_HOST="$(printf '%s' "$PROXY_URL" | sed -E 's#^[a-zA-Z]+://([^:/]+).*#\1#')"
  PROXY_PORT="$(printf '%s' "$PROXY_URL" | sed -E 's#^[a-zA-Z]+://[^:/]+:([0-9]+).*#\1#')"
  cat > "$INIT_SCRIPT" <<EOF
// 由 build-g.sh 自动生成，端口取自运行时 \$HTTP_PROXY，不要手改
System.setProperty('http.proxyHost', '$PROXY_HOST')
System.setProperty('http.proxyPort', '$PROXY_PORT')
System.setProperty('https.proxyHost', '$PROXY_HOST')
System.setProperty('https.proxyPort', '$PROXY_PORT')
EOF
fi

# --- 3. 目录：Gradle 不保证自动创建 tmpdir，先建好 ---
mkdir -p "$TMP_DIR" "$GRADLE_USER_HOME_DIR"

# --- 4. JVM 参数：single-use daemon 的 tmpdir 也必须落在 G 盘 ---
JVMARGS="-Xmx2g -Dfile.encoding=UTF-8 -Djava.io.tmpdir=$TMP_DIR"

# --- 5. 执行 ---
export JAVA_HOME="$JAVA_HOME_DIR"
export GRADLE_USER_HOME="$GRADLE_USER_HOME_DIR"
TASKS="${*:-:app:assembleDebug}"

echo "[build-g] ROOT=$ROOT"
echo "[build-g] JAVA_HOME=$JAVA_HOME"
echo "[build-g] GRADLE_USER_HOME=$GRADLE_USER_HOME"
echo "[build-g] java.io.tmpdir=$TMP_DIR"
echo "[build-g] proxy=$PROXY_HOST:$PROXY_PORT"
echo "[build-g] tasks=$TASKS"

if [[ "${BUILD_G_DRY_RUN:-0}" == "1" ]]; then
  echo "[build-g] DRY_RUN=1，退出，未启动 Gradle"
  exit 0
fi

exec "$GRADLE_BIN" -I "$INIT_SCRIPT" -Dorg.gradle.jvmargs="$JVMARGS" $TASKS --no-daemon
