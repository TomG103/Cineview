#!/usr/bin/env bash
set -euo pipefail
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_WIN="$ROOT/dist/windows"
mkdir -p "$OUT_WIN"

WORK_TMP="$(mktemp -d -t cineview_win_build.XXXXXX)"
trap 'rm -rf "$WORK_TMP"' EXIT

echo "=== Generating Windows Icon, Manifest, Resources & Embedded Release Assets ==="
python3 "$ROOT/windows/generate_assets.py" "$ROOT" "$WORK_TMP"

RES_OBJ="$WORK_TMP/cineview_res.obj"
if command -v x86_64-w64-mingw32-windres >/dev/null 2>&1; then
    (cd "$WORK_TMP" && x86_64-w64-mingw32-windres cineview.rc -O coff -o "$RES_OBJ")
elif command -v llvm-rc >/dev/null 2>&1 && command -v llvm-cvtres >/dev/null 2>&1; then
    (
        cd "$WORK_TMP"
        llvm-rc /FO cineview.res cineview.rc
        llvm-cvtres /MACHINE:X64 /OUT:"$RES_OBJ" cineview.res
    )
elif command -v wrc >/dev/null 2>&1 && command -v llvm-cvtres >/dev/null 2>&1; then
    (
        cd "$WORK_TMP"
        wrc -o cineview.res cineview.rc
        llvm-cvtres /MACHINE:X64 /OUT:"$RES_OBJ" cineview.res
    )
else
    echo "Error: Missing Windows resource compiler (need x86_64-w64-mingw32-windres or llvm-rc + llvm-cvtres)." >&2
    exit 1
fi

OUT_EXE="$OUT_WIN/Cineview-0.5.0-x86_64.exe"
rm -f "$OUT_EXE"

echo "=== Compiling Native Windows x86_64 Executable ==="
if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    x86_64-w64-mingw32-gcc \
        -mwindows -std=c17 -O2 -s -Wall -Wextra \
        -I"$WORK_TMP" \
        "$ROOT/windows/src/main.c" "$RES_OBJ" \
        -o "$OUT_EXE" \
        -lws2_32 -lbcrypt -lshell32 -ladvapi32 -luser32 -lgdi32
elif command -v winegcc >/dev/null 2>&1; then
    winegcc \
        -mwindows --target=x86_64-w64-mingw32 -std=c17 -O2 -Wall -Wextra \
        -I"$WORK_TMP" \
        "$ROOT/windows/src/main.c" "$RES_OBJ" \
        -o "$OUT_EXE" \
        -lws2_32 -lbcrypt -lshell32 -ladvapi32 -luser32 -lgdi32
else
    echo "Error: Neither x86_64-w64-mingw32-gcc nor winegcc (--target=x86_64-w64-mingw32) is installed." >&2
    exit 1
fi

chmod 0755 "$OUT_EXE"

# Verify pure Windows PE64 DLL imports (no non-system runtime DLLs)
OBJDUMP_BIN=""
for cand in llvm-objdump x86_64-w64-mingw32-objdump objdump; do
    if command -v "$cand" >/dev/null 2>&1; then
        OBJDUMP_BIN="$cand"
        break
    fi
done
if [[ -n "$OBJDUMP_BIN" ]]; then
    IMPORTS="$("$OBJDUMP_BIN" -p "$OUT_EXE" | awk '/DLL Name:/ {print tolower($3)}' | sort -u)"
    for dll in $IMPORTS; do
        case "$dll" in
            advapi32.dll|bcrypt.dll|gdi32.dll|kernel32.dll|msvcrt.dll|ntdll.dll|ole32.dll|shell32.dll|ucrtbase.dll|user32.dll|ws2_32.dll)
                ;;
            *)
                echo "Error: Unexpected non-system DLL import in Windows EXE: $dll" >&2
                exit 1
                ;;
        esac
    done
fi

OUT_ZIP="$OUT_WIN/Cineview-0.5.0-Windows-x86_64.zip"
rm -f "$OUT_ZIP"
python3 - "$OUT_EXE" "$ROOT/LICENSE" "$OUT_ZIP" << 'PYEOF'
import sys
import zipfile
from pathlib import Path

exe_path = Path(sys.argv[1])
lic_path = Path(sys.argv[2])
zip_path = Path(sys.argv[3])

readme_win = """Cineview 0.5.0 — Cinema Director's Viewfinder (Windows 10 / 11 x64)
====================================================================

Quick Start:
  1. Double-click Cineview-0.5.0-x86_64.exe (portable single-file app; no installer required).
  2. Grant camera permission when prompted to use your integrated or USB webcam,
     or use the built-in Cinema Studio Simulator scene.
  3. Reference stills with metadata slates are saved directly to:
     %USERPROFILE%\\Pictures\\Cineview\\

Requirements:
  - Windows 10 (64-bit) or Windows 11 (uses built-in Microsoft Edge / Chromium WebGL2 runtime).
"""

def add_clean(zf: zipfile.ZipFile, arcname: str, payload: bytes) -> None:
    zi = zipfile.ZipInfo(filename=arcname, date_time=(2026, 12, 7, 0, 0, 0))
    zi.compress_type = zipfile.ZIP_DEFLATED
    zi.external_attr = 0o644 << 16
    zf.writestr(zi, payload)

with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    add_clean(zf, f"Cineview-0.5.0-Windows-x86_64/{exe_path.name}", exe_path.read_bytes())
    add_clean(zf, "Cineview-0.5.0-Windows-x86_64/README-Windows.txt", readme_win.encode("utf-8"))
    if lic_path.exists():
        add_clean(zf, "Cineview-0.5.0-Windows-x86_64/LICENSE.txt", lic_path.read_bytes())
PYEOF

echo "Windows release artifacts built successfully:"
ls -lh "$OUT_EXE" "$OUT_ZIP"
