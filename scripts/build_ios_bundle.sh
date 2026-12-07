#!/usr/bin/env bash
set -euo pipefail
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_IOS="$ROOT/dist/ios"
mkdir -p "$OUT_IOS"

# 1. Sync web-core into Xcode iOS bundle with clean permissions
rm -rf "$ROOT/ios/Cineview/www"
cp -a "$ROOT/web-core" "$ROOT/ios/Cineview/www"
chmod -R u+rwX,go+rX,go-w "$ROOT/ios"

# 2. Generate installable iOS .mobileconfig WebClip profile
python3 "$ROOT/packaging/ios/generate_mobileconfig.py" \
    --url "https://cineview.local:8443/index.html" \
    --icon "$ROOT/shared/icon.svg" \
    --out "$OUT_IOS/Cineview-iPhone.mobileconfig"
chmod 0644 "$OUT_IOS/Cineview-iPhone.mobileconfig"

# 3. Copy LAN HTTPS server & package standalone iOS PWA archive (anonymized root:root ownership)
cp "$ROOT/packaging/ios/cineview-mobile-https-server.py" "$OUT_IOS/cineview-mobile-https-server.py"
chmod 0755 "$OUT_IOS/cineview-mobile-https-server.py"

PWA_STAGE="$(mktemp -d -t cineview_ios_pwa.XXXXXX)"
trap 'rm -rf "$PWA_STAGE"' EXIT
mkdir -p "$PWA_STAGE/Cineview-iOS-PWA/www"
cp -a "$ROOT/web-core/." "$PWA_STAGE/Cineview-iOS-PWA/www/"
cp "$ROOT/packaging/ios/cineview-mobile-https-server.py" "$PWA_STAGE/Cineview-iOS-PWA/"
cp "$OUT_IOS/Cineview-iPhone.mobileconfig" "$PWA_STAGE/Cineview-iOS-PWA/"
chmod -R u+rwX,go+rX,go-w "$PWA_STAGE/Cineview-iOS-PWA"
chmod 0755 "$PWA_STAGE/Cineview-iOS-PWA/cineview-mobile-https-server.py"

rm -f "$OUT_IOS/Cineview-iOS-PWA.tar.gz" "$OUT_IOS/Cineview-Xcode-iOS-Source.tar.gz"
tar --owner=0 --group=0 --numeric-owner -czf "$OUT_IOS/Cineview-iOS-PWA.tar.gz" -C "$PWA_STAGE" Cineview-iOS-PWA

# 4. Package ready-to-build Xcode iOS project tarball (anonymized root:root ownership)
tar --owner=0 --group=0 --numeric-owner -czf "$OUT_IOS/Cineview-Xcode-iOS-Source.tar.gz" -C "$ROOT" ios

echo "iOS artifacts created in $OUT_IOS"
ls -lh "$OUT_IOS"
