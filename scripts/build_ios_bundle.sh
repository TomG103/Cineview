#!/usr/bin/env bash
set -euo pipefail
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_IOS="$ROOT/dist/ios"
mkdir -p "$OUT_IOS" "$ROOT/ios/Cineview/Assets.xcassets/AppIcon.appiconset"

# 1. Render 1024x1024 opaque RGB AppIcon PNG (no alpha channel, required by Xcode/iOS)
APPICON_OUT="$ROOT/ios/Cineview/Assets.xcassets/AppIcon.appiconset/AppIcon-1024.png"
python3 - "$ROOT/shared/icon.svg" "$APPICON_OUT" << 'PYEOF'
import struct
import sys
import zlib
from pathlib import Path

svg_path, out_png = sys.argv[1], sys.argv[2]
w, h = 1024, 1024
rgb_rows = []

try:
    import gi
    gi.require_version("GdkPixbuf", "2.0")
    from gi.repository import GdkPixbuf
    fg = GdkPixbuf.Pixbuf.new_from_file_at_scale(svg_path, w, h, True)
    bg = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, w, h)
    bg.fill(0x06080CFF)
    fg.composite(bg, 0, 0, w, h, 0, 0, 1.0, 1.0, GdkPixbuf.InterpType.BILINEAR, 255)
    pixels = bg.get_pixels()
    stride = bg.get_rowstride()
    n_ch = bg.get_n_channels()
    for y in range(h):
        row = bytearray([0])
        base = y * stride
        for x in range(w):
            p = base + x * n_ch
            row.extend(pixels[p : p + 3])
        rgb_rows.append(bytes(row))
except Exception:
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            dx, dy = x - 512, y - 512
            r2 = dx * dx + dy * dy
            if r2 <= 240 * 240 and abs(dy) <= 10:
                row.extend([56, 189, 248])
            elif r2 <= 330 * 330:
                row.extend([13, 25, 43])
            elif r2 <= 420 * 420:
                row.extend([245, 158, 11])
            else:
                row.extend([6, 8, 12])
        rgb_rows.append(bytes(row))

raw = b"".join(rgb_rows)
def chunk(tag: bytes, data: bytes) -> bytes:
    return struct.pack("!I", len(data)) + tag + data + struct.pack("!I", zlib.crc32(tag + data) & 0xFFFFFFFF)

ihdr = struct.pack("!IIBBBBB", w, h, 8, 2, 0, 0, 0)  # color_type=2 (truecolor RGB, opaque)
Path(out_png).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
PYEOF

# 2. Sync web-core into Xcode iOS bundle with clean permissions
rm -rf "$ROOT/ios/Cineview/www"
cp -a "$ROOT/web-core" "$ROOT/ios/Cineview/www"
chmod -R u+rwX,go+rX,go-w "$ROOT/ios"

# 3. Generate installable iOS .mobileconfig WebClip profile
HOST_LOCAL="$(hostname 2>/dev/null || echo cineview)"
python3 "$ROOT/packaging/ios/generate_mobileconfig.py" \
    --url "https://${HOST_LOCAL}.local:8443/index.html" \
    --icon "$ROOT/shared/icon.svg" \
    --out "$OUT_IOS/Cineview-iPhone.mobileconfig"
chmod 0644 "$OUT_IOS/Cineview-iPhone.mobileconfig"

# 4. Copy LAN HTTPS server & package standalone iOS PWA archive (anonymized root:root ownership)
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

# 5. Package ready-to-build Xcode iOS project tarball (anonymized root:root ownership)
tar --owner=0 --group=0 --numeric-owner -czf "$OUT_IOS/Cineview-Xcode-iOS-Source.tar.gz" -C "$ROOT" ios

echo "iOS artifacts created in $OUT_IOS"
ls -lh "$OUT_IOS"
