#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MAC_TARGET="${MAC_HOST:-}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mac)
            MAC_TARGET="${2:-}"
            shift 2
            ;;
        -h|--help)
            cat << 'EOF'
Usage: ./scripts/build_all.sh [--mac <user@mac-host>]

Builds all Cineview distributions locally into dist/:
  1. Linux binary, Arch .pkg.tar.zst, AppImage, & Flatpak
  2. Linux headless self-test verification
  3. Signed Android APK (auto-bootstrapping SDK tools into .tools/android-sdk)
  4. iOS WebClip (.mobileconfig), LAN PWA tarball, & Xcode source tarball
  5. (Optional) iOS .ipa via remote SSH to your Mac when --mac or MAC_HOST is set
EOF
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
done

echo "=== [1/4] Building Linux Binary & Packages ==="
"$ROOT/scripts/build_linux_packages.sh"

echo "=== [2/4] Running Linux Headless Self-Test ==="
"$ROOT/dist/linux/cineview" --headless-self-test /tmp/cineview_build_verify

echo "=== [3/4] Building Signed Android APK ==="
"$ROOT/scripts/build_android_apk.sh"

echo "=== [4/4] Building iOS Bundles & Xcode Source Tarball ==="
"$ROOT/scripts/build_ios_bundle.sh"

if [[ -n "$MAC_TARGET" ]]; then
    echo "=== [5/5] Building iOS .ipa via Mac SSH ($MAC_TARGET) ==="
    "$ROOT/scripts/build_ios_ipa.sh" "$MAC_TARGET"
fi

echo ""
echo "=== Local Build Complete — Generated Artifacts ==="
find "$ROOT/dist" -maxdepth 2 -type f -print0 | sort -z | xargs -0 -r ls -lh
