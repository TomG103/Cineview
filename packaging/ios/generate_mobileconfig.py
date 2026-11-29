#!/usr/bin/env python3
"""Generate Apple iOS .mobileconfig WebClip profile & LAN HTTPS camera server."""

import argparse
import base64
import plistlib
import shutil
import subprocess
import uuid
from pathlib import Path


def make_png_icon_bytes(svg_path: Path, out_png: Path) -> bytes:
    """Create a 180x180 PNG icon for iOS WebClip using python or fallback solid PNG."""
    # Render crisp PNG via python3 gi/cairo/rsvg if available, else minimal valid PNG
    try:
        import gi
        gi.require_version("GdkPixbuf", "2.0")
        from gi.repository import GdkPixbuf
        pixbuf = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(svg_path), 180, 180, True)
        pixbuf.savev(str(out_png), "png", [], [])
        return out_png.read_bytes()
    except Exception:
        # Pure-stdlib 180x180 dark cinema lens PNG fallback
        import struct
        import zlib
        w, h = 180, 180
        rows = []
        for y in range(h):
            row = bytearray([0])
            for x in range(w):
                dx = x - 90
                dy = y - 90
                r2 = dx * dx + dy * dy
                if r2 <= 44 * 44 and abs(dy) <= 2:
                    row.extend([56, 189, 248, 255])
                elif r2 <= 58 * 58:
                    row.extend([13, 25, 43, 255])
                elif r2 <= 74 * 74:
                    row.extend([42, 50, 65, 255])
                else:
                    row.extend([9, 11, 15, 255])
            rows.append(bytes(row))
        raw = b"".join(rows)

        def chunk(tag: bytes, data: bytes) -> bytes:
            return struct.pack("!I", len(data)) + tag + data + struct.pack("!I", zlib.crc32(tag + data) & 0xFFFFFFFF)

        ihdr = struct.pack("!IIBBBBB", w, h, 8, 6, 0, 0, 0)
        png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
        out_png.write_bytes(png)
        return png


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", default="https://cineview.local:8443/index.html")
    parser.add_argument("--icon", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_png = out_path.parent / ".tmp_ios_icon.png"
    icon_bytes = make_png_icon_bytes(Path(args.icon), tmp_png)
    if tmp_png.exists():
        tmp_png.unlink()

    profile = {
        "PayloadContent": [
            {
                "FullScreen": True,
                "Icon": icon_bytes,
                "IgnoreManifestScope": True,
                "IsRemovable": True,
                "Label": "Cineview",
                "PayloadDescription": "Installs Cineview Director's Viewfinder as a full-screen iPhone app",
                "PayloadDisplayName": "Cineview WebClip",
                "PayloadIdentifier": "io.cineview.app.webclip",
                "PayloadType": "com.apple.webClip.managed",
                "PayloadUUID": str(uuid.uuid4()).upper(),
                "PayloadVersion": 1,
                "Precomposed": True,
                "URL": args.url,
            }
        ],
        "PayloadDescription": "Cineview Cinema Director's Viewfinder — Install full-screen Home Screen app on iPhone/iPad.",
        "PayloadDisplayName": "Cineview Director's Viewfinder",
        "PayloadIdentifier": "io.cineview.app.profile",
        "PayloadOrganization": "Cineview",
        "PayloadRemovalDisallowed": False,
        "PayloadType": "Configuration",
        "PayloadUUID": str(uuid.uuid4()).upper(),
        "PayloadVersion": 1,
    }

    with out_path.open("wb") as f:
        plistlib.dump(profile, f, fmt=plistlib.FMT_XML)
    print(f"Generated iOS mobileconfig: {out_path}")


if __name__ == "__main__":
    main()
