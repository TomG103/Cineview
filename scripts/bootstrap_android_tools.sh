#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${1:-$ROOT/.tools/android-sdk}"

find_tools() {
    AAPT2="$(find "$TOOLS_DIR" -type f -name 'aapt2' 2>/dev/null | head -n1 || true)"
    D8="$(find "$TOOLS_DIR" -type f -name 'd8' 2>/dev/null | head -n1 || true)"
    ZIPALIGN="$(find "$TOOLS_DIR" -type f -name 'zipalign' 2>/dev/null | head -n1 || true)"
    APKSIGNER="$(find "$TOOLS_DIR" -type f -name 'apksigner' 2>/dev/null | head -n1 || true)"
    ANDROID_JAR="$(find "$TOOLS_DIR" -type f -name 'android.jar' 2>/dev/null | head -n1 || true)"
}

find_tools
if [[ -n "$AAPT2" && -n "$D8" && -n "$ZIPALIGN" && -n "$APKSIGNER" && -n "$ANDROID_JAR" ]]; then
    echo "Android SDK tools already present in $TOOLS_DIR"
    exit 0
fi

mkdir -p "$TOOLS_DIR/platforms" "$TOOLS_DIR/build-tools"

echo "Bootstrapping Android SDK Platform 34 & Build-Tools into $TOOLS_DIR ..."

URLS=$(python3 - << 'PYEOF'
import urllib.request
import xml.etree.ElementTree as ET

REPO_URL = "https://dl.google.com/android/repository/repository2-3.xml"
BASE_URL = "https://dl.google.com/android/repository/"

plat_url = BASE_URL + "platform-34_r03.zip"
bt_url = BASE_URL + "build-tools_r34-linux.zip"

try:
    req = urllib.request.Request(REPO_URL, headers={"User-Agent": "Cineview-Bootstrap/1.0"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        xml_data = resp.read()
    root = ET.fromstring(xml_data)

    def find_archive(pkg_paths, require_linux=False):
        for target_path in pkg_paths:
            for pkg in root.iter("remotePackage"):
                if pkg.attrib.get("path") != target_path:
                    continue
                for arch in pkg.findall("./archives/archive"):
                    host_el = arch.find("host-os")
                    host = host_el.text.strip() if host_el is not None and host_el.text else ""
                    if require_linux and host != "linux":
                        continue
                    url_el = arch.find("./complete/url")
                    if url_el is not None and url_el.text:
                        u = url_el.text.strip()
                        return u if u.startswith("http") else BASE_URL + u
        return None

    found_plat = find_archive(["platforms;android-34"], require_linux=False)
    found_bt = find_archive(["build-tools;35.0.0", "build-tools;34.0.0"], require_linux=True)
    if found_plat:
        plat_url = found_plat
    if found_bt:
        bt_url = found_bt
except Exception:
    pass

print(plat_url)
print(bt_url)
PYEOF
)

PLAT_URL="$(printf '%s\n' "$URLS" | sed -n '1p')"
BT_URL="$(printf '%s\n' "$URLS" | sed -n '2p')"

download_file() {
    local url="$1"
    local dest="$2"
    echo "Downloading $url ..."
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 -o "$dest" "$url"
    else
        python3 - "$url" "$dest" << 'PYEOF'
import sys, urllib.request
urllib.request.urlretrieve(sys.argv[1], sys.argv[2])
PYEOF
    fi
}

PLAT_ZIP="$TOOLS_DIR/platform.zip"
BT_ZIP="$TOOLS_DIR/build-tools.zip"

download_file "$PLAT_URL" "$PLAT_ZIP"
download_file "$BT_URL" "$BT_ZIP"

echo "Extracting Android SDK Platform & Build-Tools..."
unzip -q -o "$PLAT_ZIP" -d "$TOOLS_DIR/platforms"
unzip -q -o "$BT_ZIP" -d "$TOOLS_DIR/build-tools"
rm -f "$PLAT_ZIP" "$BT_ZIP"

find_tools
for req in "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER" "$ANDROID_JAR"; do
    if [[ -z "$req" || ! -e "$req" ]]; then
        echo "Error: Failed to locate required Android SDK tool inside $TOOLS_DIR" >&2
        exit 1
    fi
done

chmod +x "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER"
echo "Android SDK tools bootstrapped successfully:"
echo "  aapt2:      $AAPT2"
echo "  d8:         $D8"
echo "  zipalign:   $ZIPALIGN"
echo "  apksigner:  $APKSIGNER"
echo "  android.jar:$ANDROID_JAR"
