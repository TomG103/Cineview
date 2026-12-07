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
STAGE_TMP="$(mktemp -d -t cineview_sdk_bootstrap.XXXXXX)"
trap 'rm -rf "$STAGE_TMP"' EXIT

echo "Bootstrapping Android SDK Platform 34 & Build-Tools into $TOOLS_DIR (with HTTPS + checksum verification)..."

python3 - "$STAGE_TMP" << 'PYEOF'
import hashlib
import sys
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

stage_dir = Path(sys.argv[1])
REPO_URL = "https://dl.google.com/android/repository/repository2-3.xml"
BASE_URL = "https://dl.google.com/android/repository/"

req = urllib.request.Request(REPO_URL, headers={"User-Agent": "Cineview-Bootstrap/0.5.0"})
with urllib.request.urlopen(req, timeout=30) as resp:
    xml_data = resp.read()
root = ET.fromstring(xml_data)


def find_verified_archive(pkg_paths, require_linux=False):
    for target_path in pkg_paths:
        for pkg in root.iter("remotePackage"):
            if pkg.attrib.get("path") != target_path:
                continue
            for arch in pkg.findall("./archives/archive"):
                host_el = arch.find("host-os")
                host = host_el.text.strip() if host_el is not None and host_el.text else ""
                if require_linux and host != "linux":
                    continue
                complete = arch.find("./complete")
                if complete is None:
                    continue
                url_el = complete.find("url")
                csum_el = complete.find("checksum")
                if url_el is None or not url_el.text or csum_el is None or not csum_el.text:
                    continue
                raw_url = url_el.text.strip()
                if raw_url.startswith("https://dl.google.com/android/repository/"):
                    full_url = raw_url
                elif "://" not in raw_url and not raw_url.startswith("/"):
                    full_url = BASE_URL + raw_url
                else:
                    raise RuntimeError(f"Refusing untrusted archive URL: {raw_url}")
                csum = csum_el.text.strip().lower()
                ctype = (csum_el.attrib.get("type") or "").strip().lower()
                return full_url, csum, ctype
    raise RuntimeError(f"Could not locate verified archive in {REPO_URL} for {pkg_paths}")


def download_and_verify(url: str, expected_hex: str, ctype: str, dest: Path):
    if not url.startswith("https://dl.google.com/android/repository/"):
        raise RuntimeError(f"Refusing non-HTTPS or untrusted host: {url}")
    print(f"Downloading {url} ...")
    r = urllib.request.Request(url, headers={"User-Agent": "Cineview-Bootstrap/0.5.0"})
    if ctype == "sha-256" or ctype == "sha256" or len(expected_hex) == 64:
        h = hashlib.sha256()
    elif ctype == "sha-1" or ctype == "sha1" or len(expected_hex) == 40:
        h = hashlib.sha1()
    else:
        raise RuntimeError(f"Unsupported checksum format ({ctype}, len={len(expected_hex)})")

    with urllib.request.urlopen(r, timeout=120) as resp, dest.open("wb") as out:
        while True:
            chunk = resp.read(1024 * 256)
            if not chunk:
                break
            h.update(chunk)
            out.write(chunk)

    actual = h.hexdigest().lower()
    if actual != expected_hex:
        dest.unlink(missing_ok=True)
        raise RuntimeError(f"Checksum mismatch for {url}: expected {expected_hex}, got {actual}")
    print(f"Verified checksum ({actual[:16]}...)")


plat_url, plat_sum, plat_type = find_verified_archive(["platforms;android-34"], require_linux=False)
bt_url, bt_sum, bt_type = find_verified_archive(["build-tools;35.0.0", "build-tools;34.0.0"], require_linux=True)

download_and_verify(plat_url, plat_sum, plat_type, stage_dir / "platform.zip")
download_and_verify(bt_url, bt_sum, bt_type, stage_dir / "build-tools.zip")
PYEOF

echo "Extracting Android SDK Platform & Build-Tools..."
unzip -q -o "$STAGE_TMP/platform.zip" -d "$TOOLS_DIR/platforms"
unzip -q -o "$STAGE_TMP/build-tools.zip" -d "$TOOLS_DIR/build-tools"

find_tools
for req in "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER" "$ANDROID_JAR"; do
    if [[ -z "$req" || ! -e "$req" ]]; then
        echo "Error: Failed to locate required Android SDK tool inside $TOOLS_DIR" >&2
        exit 1
    fi
done

chmod +x "$AAPT2" "$D8" "$ZIPALIGN" "$APKSIGNER"
echo "Android SDK tools bootstrapped successfully."
