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
  1. Linux binary, Arch .pkg.tar.zst, Type 2 SquashFS AppImage, & Flatpak
  2. Linux native & AppImage headless self-test verification
  3. Signed Android APK (auto-bootstrapping SDK tools into .tools/android-sdk)
  4. iOS WebClip (.mobileconfig), LAN PWA tarball, & Xcode source tarball
  5. Windows 10/11 x86_64 native .exe & portable .zip (+ Wine self-test when available)
  6. (Optional) iOS .ipa via remote SSH to your Mac when --mac or MAC_HOST is set
EOF
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
done

echo "=== [1/5] Building Linux Binary & Packages ==="
"$ROOT/scripts/build_linux_packages.sh"

echo "=== [2/5] Running Linux Native & AppImage Headless Self-Tests ==="
"$ROOT/dist/linux/cineview" --headless-self-test
"$ROOT/dist/appimage/Cineview-0.5.0-x86_64.AppImage" --headless-self-test

echo "=== [3/5] Building Signed Android APK ==="
"$ROOT/scripts/build_android_apk.sh"

echo "=== [4/5] Building iOS Bundles & Xcode Source Tarball ==="
"$ROOT/scripts/build_ios_bundle.sh"

echo "=== [5/5] Building Windows x86_64 Executable & Zip ==="
"$ROOT/scripts/build_windows.sh"

if [[ -n "$MAC_TARGET" ]]; then
    echo "=== [6/6] Building iOS .ipa via Mac SSH ($MAC_TARGET) ==="
    "$ROOT/scripts/build_ios_ipa.sh" "$MAC_TARGET"
fi

echo ""
echo "=== Local Build Complete — Generated Artifacts ==="
find "$ROOT/dist" -maxdepth 2 -type f -print0 | sort -z | xargs -0 -r ls -lh
