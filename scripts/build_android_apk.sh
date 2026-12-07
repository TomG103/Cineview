#!/usr/bin/env bash
set -euo pipefail
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${1:-$ROOT/.tools/android-sdk}"

locate_tools() {
    AAPT2="$(find "$TOOLS_DIR" -type f -name 'aapt2' 2>/dev/null | head -n1 || true)"
    D8="$(find "$TOOLS_DIR" -type f -name 'd8' 2>/dev/null | head -n1 || true)"
    ZIPALIGN="$(find "$TOOLS_DIR" -type f -name 'zipalign' 2>/dev/null | head -n1 || true)"
    APKSIGNER="$(find "$TOOLS_DIR" -type f -name 'apksigner' 2>/dev/null | head -n1 || true)"
    ANDROID_JAR="$(find "$TOOLS_DIR" -type f -name 'android.jar' 2>/dev/null | head -n1 || true)"
}

locate_tools
if [[ -z "$AAPT2" || -z "$D8" || -z "$ZIPALIGN" || -z "$APKSIGNER" || -z "$ANDROID_JAR" ]]; then
    "$ROOT/scripts/bootstrap_android_tools.sh" "$TOOLS_DIR"
    locate_tools
fi

for req in "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER" "$ANDROID_JAR"; do
    if [[ -z "$req" || ! -e "$req" ]]; then
        echo "Missing required Android toolchain artifact in $TOOLS_DIR" >&2
        exit 1
    fi
done

# Resolve JDK (prefer explicit JAVA_HOME, bundled jdk-* in TOOLS_DIR, or system JDK)
RESOLVED_JAVA_HOME="${JAVA_HOME:-}"
if [[ -z "$RESOLVED_JAVA_HOME" ]]; then
    RESOLVED_JAVA_HOME="$(find "$TOOLS_DIR" -maxdepth 2 -type d -name 'jdk-*' 2>/dev/null | head -n1 || true)"
fi
if [[ -z "$RESOLVED_JAVA_HOME" && -d "/usr/lib/jvm/default" ]]; then
    RESOLVED_JAVA_HOME="/usr/lib/jvm/default"
fi
if [[ -z "$RESOLVED_JAVA_HOME" ]] && command -v javac >/dev/null 2>&1; then
    RESOLVED_JAVA_HOME="$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")"
fi
if [[ -n "$RESOLVED_JAVA_HOME" ]]; then
    export JAVA_HOME="$RESOLVED_JAVA_HOME"
    export PATH="$JAVA_HOME/bin:$PATH"
fi

for cmd in java javac keytool; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "Missing required JDK binary: $cmd" >&2
        exit 1
    fi
done

# Sync web-core into android assets
rm -rf "$ROOT/android/app/src/main/assets/www"
mkdir -p "$ROOT/android/app/src/main/assets/www"
cp -a "$ROOT/web-core/." "$ROOT/android/app/src/main/assets/www/"

BUILD_TMP="$(mktemp -d -t cineview_apk_build.XXXXXX)"
trap 'rm -rf "$BUILD_TMP"' EXIT
mkdir -p "$BUILD_TMP/res_flat" "$BUILD_TMP/gen" "$BUILD_TMP/classes" "$BUILD_TMP/dex" "$ROOT/dist/android" "$ROOT/.tools"

# Generate legacy-compatible manifest with package attribute & uses-sdk for manual aapt2 link
python3 - "$ROOT/android/app/src/main/AndroidManifest.xml" "$BUILD_TMP/AndroidManifest.xml" << 'PYEOF'
import sys
from pathlib import Path

src = Path(sys.argv[1]).read_text(encoding="utf-8")
if 'package="' not in src:
    src = src.replace('<manifest ', '<manifest package="io.cineview.app" ', 1)
Path(sys.argv[2]).write_text(src, encoding="utf-8")
PYEOF

"$AAPT2" compile --dir "$ROOT/android/app/src/main/res" -o "$BUILD_TMP/res.zip"
"$AAPT2" link \
    -o "$BUILD_TMP/unaligned.apk" \
    --manifest "$BUILD_TMP/AndroidManifest.xml" \
    --min-sdk-version 26 \
    --target-sdk-version 34 \
    --version-code 1 \
    --version-name 0.5.0 \
    -I "$ANDROID_JAR" \
    --java "$BUILD_TMP/gen" \
    "$BUILD_TMP/res.zip"

javac -Xlint:-options -source 11 -target 11 \
    -classpath "$ANDROID_JAR" \
    -d "$BUILD_TMP/classes" \
    "$BUILD_TMP/gen/io/cineview/app/R.java" \
    "$ROOT/android/app/src/main/java/io/cineview/app/MainActivity.java"

CLASS_FILES=()
while IFS= read -r -d '' f; do
    CLASS_FILES+=("$f")
done < <(find "$BUILD_TMP/classes" -name '*.class' -print0)

"$D8" --min-api 26 --lib "$ANDROID_JAR" --output "$BUILD_TMP/dex" "${CLASS_FILES[@]}"

python3 - "$BUILD_TMP/unaligned.apk" "$BUILD_TMP/dex/classes.dex" "$ROOT/android/app/src/main/assets" << 'PYEOF'
import sys, zipfile
from pathlib import Path

apk_path = Path(sys.argv[1])
dex_path = Path(sys.argv[2])
assets_root = Path(sys.argv[3])

with zipfile.ZipFile(apk_path, "a", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.write(dex_path, "classes.dex")
    for p in sorted(assets_root.rglob("*")):
        if p.is_file():
            rel = p.relative_to(assets_root.parent).as_posix()
            zf.write(p, rel)
PYEOF

"$ZIPALIGN" -f -p 4 "$BUILD_TMP/unaligned.apk" "$BUILD_TMP/aligned.apk"

KEYSTORE="${CINEVIEW_KS_FILE:-$ROOT/.tools/cineview-release.jks}"
KEY_ALIAS="${CINEVIEW_KEY_ALIAS:-cineview}"
PASS_FILE="$BUILD_TMP/ks.pass"
KEY_PASS_FILE="$BUILD_TMP/key.pass"

if [[ -n "${CINEVIEW_KS_PASS:-}" ]]; then
    (umask 0077; printf '%s\n' "$CINEVIEW_KS_PASS" > "$PASS_FILE")
    (umask 0077; printf '%s\n' "${CINEVIEW_KEY_PASS:-$CINEVIEW_KS_PASS}" > "$KEY_PASS_FILE")
else
    LOCAL_PASS_STORE="$ROOT/.tools/cineview-keystore.pass"
    if [[ ! -f "$LOCAL_PASS_STORE" ]]; then
        (
            umask 0077
            python3 -c 'import secrets; print(secrets.token_hex(24))' > "$LOCAL_PASS_STORE"
        )
    fi
    chmod 600 "$LOCAL_PASS_STORE"
    cp "$LOCAL_PASS_STORE" "$PASS_FILE"
    cp "$LOCAL_PASS_STORE" "$KEY_PASS_FILE"
    chmod 600 "$PASS_FILE" "$KEY_PASS_FILE"
fi

if [[ ! -f "$KEYSTORE" ]]; then
    (
        umask 0077
        keytool -genkeypair \
            -keystore "$KEYSTORE" \
            -storepass:file "$PASS_FILE" \
            -keypass:file "$KEY_PASS_FILE" \
            -alias "$KEY_ALIAS" \
            -keyalg RSA \
            -keysize 2048 \
            -validity 10000 \
            -dname "CN=Cineview, OU=Mobile, O=Cineview, C=US"
    )
    chmod 600 "$KEYSTORE"
fi

OUT_APK="$ROOT/dist/android/Cineview-0.5.0.apk"
rm -f "$OUT_APK" "${OUT_APK}.idsig"
"$APKSIGNER" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias "$KEY_ALIAS" \
    --ks-pass "file:$PASS_FILE" \
    --key-pass "file:$KEY_PASS_FILE" \
    --out "$OUT_APK" \
    "$BUILD_TMP/aligned.apk"

"$APKSIGNER" verify --verbose "$OUT_APK"
echo "APK built successfully: $OUT_APK"
