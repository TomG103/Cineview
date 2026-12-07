#!/usr/bin/env python3
"""Generate multi-size Windows .ico, Win32 .rc/manifest, and embedded C asset table from web-core & shared."""

import struct
import sys
import zlib
from pathlib import Path

MIME_MAP = {
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".webmanifest": "application/manifest+json; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".ico": "image/x-icon",
    ".cube": "text/plain; charset=utf-8",
}


def render_png_bytes(svg_path: Path, size: int) -> bytes:
    try:
        import gi
        gi.require_version("GdkPixbuf", "2.0")
        from gi.repository import GdkPixbuf
        pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(svg_path), size, size, True)
        ok, buf = pb.save_to_bufferv("png", [], [])
        if ok:
            return bytes(buf)
    except Exception:
        pass

    # Pure-stdlib crisp RGBA cinema reticle icon fallback
    cx = (size - 1) / 2.0
    cy = (size - 1) / 2.0
    scale = size / 256.0
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            dx = (x - cx) / scale
            dy = (y - cy) / scale
            r2 = dx * dx + dy * dy
            if r2 <= 58 * 58 and abs(dy) <= max(2.0, 3.0 / scale):
                row.extend([56, 189, 248, 255])
            elif r2 <= 78 * 78:
                row.extend([13, 25, 43, 255])
            elif r2 <= 102 * 102:
                row.extend([245, 158, 11, 255])
            elif abs(dx) <= 116 and abs(dy) <= 116:
                row.extend([9, 11, 15, 255])
            else:
                row.extend([0, 0, 0, 0])
        rows.append(bytes(row))

    raw = b"".join(rows)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack("!I", len(data)) + tag + data + struct.pack("!I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack("!IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")


def build_ico(svg_path: Path, out_ico: Path) -> bytes:
    sizes = [16, 32, 48, 256]
    frames = [(sz, render_png_bytes(svg_path, sz)) for sz in sizes]

    header = struct.pack("<HHH", 0, 1, len(frames))
    entries = bytearray()
    payloads = bytearray()
    offset = 6 + 16 * len(frames)

    for sz, png in frames:
        w_byte = 0 if sz >= 256 else sz
        h_byte = 0 if sz >= 256 else sz
        entries.extend(
            struct.pack(
                "<BBBBHHII",
                w_byte,
                h_byte,
                0,
                0,
                1,
                32,
                len(png),
                offset,
            )
        )
        payloads.extend(png)
        offset += len(png)

    ico_bytes = header + bytes(entries) + bytes(payloads)
    out_ico.write_bytes(ico_bytes)
    return ico_bytes


def format_c_array(data: bytes) -> str:
    if not data:
        return "0x00"
    lines = []
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk))
    return ",\n".join(lines)


def main() -> None:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <repo_root> <out_build_dir>", file=sys.stderr)
        sys.exit(2)

    root = Path(sys.argv[1]).resolve()
    out_dir = Path(sys.argv[2]).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    svg_path = root / "shared" / "icon.svg"
    ico_path = out_dir / "cineview.ico"
    ico_bytes = build_ico(svg_path, ico_path)

    manifest_xml = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="0.5.0.0" processorArchitecture="amd64" name="io.cineview.Cineview" type="win32"/>
  <description>Cineview Cinema Director's Viewfinder</description>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2,PerMonitor</dpiAwareness>
    </windowsSettings>
  </application>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
    </application>
  </compatibility>
</assembly>
"""
    (out_dir / "cineview.manifest").write_text(manifest_xml, encoding="utf-8")

    rc_text = """#define RT_MANIFEST 24

101 ICON "cineview.ico"
1 RT_MANIFEST "cineview.manifest"

1 VERSIONINFO
FILEVERSION 0,5,0,0
PRODUCTVERSION 0,5,0,0
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS 0x40004L
FILETYPE 0x1L
FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "Cineview Project\\0"
            VALUE "FileDescription", "Cineview - Cinema Director's Viewfinder\\0"
            VALUE "FileVersion", "0.5.0\\0"
            VALUE "InternalName", "Cineview\\0"
            VALUE "LegalCopyright", "Copyright (c) 2026 Cineview Contributors (MIT)\\0"
            VALUE "OriginalFilename", "Cineview-0.5.0-x86_64.exe\\0"
            VALUE "ProductName", "Cineview\\0"
            VALUE "ProductVersion", "0.5.0\\0"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x409, 1200
    END
END
"""
    (out_dir / "cineview.rc").write_text(rc_text, encoding="utf-8")

    web_core = root / "web-core"
    shared = root / "shared"

    assets: list[tuple[str, str, bytes]] = []
    for p in sorted(web_core.rglob("*")):
        if p.is_file():
            rel = "/" + p.relative_to(web_core).as_posix()
            mime = MIME_MAP.get(p.suffix.lower(), "application/octet-stream")
            assets.append((rel, mime, p.read_bytes()))

    assets.append(("/favicon.ico", "image/x-icon", ico_bytes))
    assets.append(("/shared/sensors.json", "application/json; charset=utf-8", (shared / "sensors.json").read_bytes()))
    assets.append(("/shared/lenses.json", "application/json; charset=utf-8", (shared / "lenses.json").read_bytes()))
    for cube in sorted((shared / "luts").glob("*.cube")):
        assets.append((f"/shared/luts/{cube.name}", "text/plain; charset=utf-8", cube.read_bytes()))

    hdr_lines = [
        "#pragma once",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "    const char* route;",
        "    const char* mime;",
        "    const uint8_t* data;",
        "    size_t size;",
        "} EmbeddedAsset;",
        "",
    ]

    table_entries = []
    for idx, (route, mime, raw) in enumerate(assets):
        sym = f"kAssetData_{idx}"
        hdr_lines.append(f"static const uint8_t {sym}[{max(1, len(raw))}] = {{")
        hdr_lines.append(format_c_array(raw))
        hdr_lines.append("};")
        hdr_lines.append("")
        c_route = route.replace("\\", "\\\\").replace('"', '\\"')
        c_mime = mime.replace("\\", "\\\\").replace('"', '\\"')
        table_entries.append(f'    {{"{c_route}", "{c_mime}", {sym}, {len(raw)}U}}')

    hdr_lines.append(f"static const EmbeddedAsset kEmbeddedAssets[{len(table_entries)}] = {{")
    hdr_lines.append(",\n".join(table_entries))
    hdr_lines.append("};")
    hdr_lines.append(f"static const size_t kEmbeddedAssetCount = {len(table_entries)}U;")
    hdr_lines.append("")

    (out_dir / "embedded_assets.h").write_text("\n".join(hdr_lines), encoding="utf-8")


if __name__ == "__main__":
    main()
