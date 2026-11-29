#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_IOS="$ROOT/dist/ios"
mkdir -p "$OUT_IOS"

# 1. Sync web-core into Xcode iOS bundle
rm -rf "$ROOT/ios/Cineview/www"
cp -a "$ROOT/web-core" "$ROOT/ios/Cineview/www"

# 2. Generate installable iOS .mobileconfig WebClip profile
python3 "$ROOT/packaging/ios/generate_mobileconfig.py" \
    --url "https://cineview.local:8443/index.html" \
    --icon "$ROOT/shared/icon.svg" \
    --out "$OUT_IOS/Cineview-iPhone.mobileconfig"

# 3. Copy LAN HTTPS server & package standalone iOS PWA archive
cp "$ROOT/packaging/ios/cineview-mobile-https-server.py" "$OUT_IOS/cineview-mobile-https-server.py"
chmod +x "$OUT_IOS/cineview-mobile-https-server.py"

PWA_STAGE="/tmp/cineview_ios_pwa_stage"
rm -rf "$PWA_STAGE"
mkdir -p "$PWA_STAGE/Cineview-iOS-PWA/www"
cp -a "$ROOT/web-core/." "$PWA_STAGE/Cineview-iOS-PWA/www/"
cp "$ROOT/packaging/ios/cineview-mobile-https-server.py" "$PWA_STAGE/Cineview-iOS-PWA/"
cp "$OUT_IOS/Cineview-iPhone.mobileconfig" "$PWA_STAGE/Cineview-iOS-PWA/"
tar -czf "$OUT_IOS/Cineview-iOS-PWA.tar.gz" -C "$PWA_STAGE" Cineview-iOS-PWA

# 4. Package ready-to-build Xcode iOS project tarball (for Xcode / macOS .ipa build)
tar -czf "$OUT_IOS/Cineview-Xcode-iOS-Source.tar.gz" -C "$ROOT" ios

echo "iOS artifacts created in $OUT_IOS"
ls -lh "$OUT_IOS"
