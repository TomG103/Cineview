#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${1:-$ROOT/.tools}"

JAVA_HOME="$(find "$TOOLS_DIR" -maxdepth 2 -type d -name 'jdk-*' | head -n1)"
AAPT2="$(find "$TOOLS_DIR" -type f -name 'aapt2' | head -n1)"
D8="$(find "$TOOLS_DIR" -type f -name 'd8' | head -n1)"
ZIPALIGN="$(find "$TOOLS_DIR" -type f -name 'zipalign' | head -n1)"
APKSIGNER="$(find "$TOOLS_DIR" -type f -name 'apksigner' | head -n1)"
ANDROID_JAR="$(find "$TOOLS_DIR" -type f -name 'android.jar' | head -n1)"

for req in "$JAVA_HOME" "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER" "$ANDROID_JAR"; do
    if [[ -z "$req" || ! -e "$req" ]]; then
        echo "Missing required Android toolchain artifact in $TOOLS_DIR" >&2
        exit 1
    fi
done

export PATH="$JAVA_HOME/bin:$PATH"

# Sync web-core into android assets
rm -rf "$ROOT/android/app/src/main/assets/www"
mkdir -p "$ROOT/android/app/src/main/assets/www"
cp -a "$ROOT/web-core/." "$ROOT/android/app/src/main/assets/www/"

BUILD_TMP="/tmp/cineview_apk_build"
rm -rf "$BUILD_TMP"
mkdir -p "$BUILD_TMP/res_flat" "$BUILD_TMP/gen" "$BUILD_TMP/classes" "$BUILD_TMP/dex" "$ROOT/dist/android"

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
    -I "$ANDROID_JAR" \
    --java "$BUILD_TMP/gen" \
    "$BUILD_TMP/res.zip"

javac -source 11 -target 11 \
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

KEYSTORE="$BUILD_TMP/cineview-release.jks"
keytool -genkeypair \
    -keystore "$KEYSTORE" \
    -storepass ${CINEVIEW_KS_PASS} \
    -keypass ${CINEVIEW_KS_PASS} \
    -alias cineview \
    -keyalg RSA \
    -keysize 2048 \
    -validity 10000 \
    -dname "CN=Cineview, OU=Mobile, O=Cineview, L=Arch, S=Linux, C=US"

OUT_APK="$ROOT/dist/android/Cineview-1.0.0.apk"
"$APKSIGNER" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias cineview \
    --ks-pass pass:${CINEVIEW_KS_PASS} \
    --key-pass pass:${CINEVIEW_KS_PASS} \
    --out "$OUT_APK" \
    "$BUILD_TMP/aligned.apk"

"$APKSIGNER" verify --verbose "$OUT_APK"
echo "APK built successfully: $OUT_APK"
