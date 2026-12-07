#!/usr/bin/env bash
set -euo pipefail
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${1:-$ROOT/.tools}"
APPIMAGETOOL="$TOOLS_DIR/appimagetool-x86_64.AppImage"
BIN="$ROOT/dist/linux/cineview"

WORK_TMP="$(mktemp -d -t cineview_linux_pkg.XXXXXX)"
trap 'rm -rf "$WORK_TMP"' EXIT
export TMPDIR="$WORK_TMP"

make -C "$ROOT/linux" clean all

mkdir -p "$ROOT/dist/arch" "$ROOT/dist/appimage" "$ROOT/dist/flatpak"

ICON_256="$WORK_TMP/io.cineview.Cineview.png"
python3 - "$ROOT/shared/icon.svg" "$ICON_256" << 'PYEOF'
import struct
import sys
import zlib
from pathlib import Path

svg_path, out_png = sys.argv[1], sys.argv[2]
try:
    import gi
    gi.require_version("GdkPixbuf", "2.0")
    from gi.repository import GdkPixbuf
    pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(svg_path, 256, 256, True)
    pb.savev(out_png, "png", [], [])
except Exception:
    w, h = 256, 256
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            dx, dy = x - 128, y - 128
            r2 = dx * dx + dy * dy
            if r2 <= 62 * 62 and abs(dy) <= 3:
                row.extend([56, 189, 248, 255])
            elif r2 <= 82 * 82:
                row.extend([13, 25, 43, 255])
            elif r2 <= 104 * 104:
                row.extend([245, 158, 11, 255])
            else:
                row.extend([9, 11, 15, 255])
        rows.append(bytes(row))
    raw = b"".join(rows)
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack("!I", len(data)) + tag + data + struct.pack("!I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack("!IIBBBBB", w, h, 8, 6, 0, 0, 0)
    Path(out_png).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
PYEOF

if command -v makepkg >/dev/null 2>&1 && command -v pacman >/dev/null 2>&1; then
    echo "=== 1. Building Arch Linux Pacman Package (.pkg.tar.zst) ==="
    PKG_TMP="$WORK_TMP/arch_pkg"
    mkdir -p "$PKG_TMP/src/cineview-src/dist/linux"
    cp -a "$ROOT/linux" "$ROOT/shared" "$ROOT/packaging" "$PKG_TMP/src/cineview-src/"
    cp "$ICON_256" "$PKG_TMP/src/cineview-src/shared/icon-256.png"
    cp "$BIN" "$PKG_TMP/src/cineview-src/dist/linux/cineview"
    chmod -R u+rwX,go+rX,go-w "$PKG_TMP/src/cineview-src"
    chmod 0755 "$PKG_TMP/src/cineview-src/dist/linux/cineview"

    sed 's/^build()/build() {\n    return 0\n}\n_unused_build()/' "$ROOT/packaging/arch/PKGBUILD" > "$PKG_TMP/PKGBUILD"

    # Sanitize pacman -Qi inside makepkg so .BUILDINFO records only runtime dependencies,
    # never the builder's full personal workstation package inventory.
    PACMAN_WRAPPER="$WORK_TMP/pacman_sanitized"
    cat > "$PACMAN_WRAPPER" << 'EOF'
#!/usr/bin/env bash
if [[ "${1:-}" == "-Qi" && $# -eq 1 ]]; then
    exec /usr/bin/pacman -Qi gtk4 libadwaita libepoxy gstreamer gst-plugins-base-libs gst-plugins-good json-glib pango cairo hicolor-icon-theme 2>/dev/null
fi
exec /usr/bin/pacman "$@"
EOF
    chmod 0755 "$PACMAN_WRAPPER"

    rm -f "$ROOT/dist/arch/"cineview-*.pkg.tar.*
    (
        cd "$PKG_TMP"
        PACMAN="$PACMAN_WRAPPER" \
        PACKAGER="Cineview Contributors <noreply@cineview.invalid>" \
        BUILDDIR="$PKG_TMP" \
        PKGDEST="$ROOT/dist/arch" \
        makepkg -e -f -d --nodeps
    )
    ls -lh "$ROOT/dist/arch/"
else
    echo "=== 1. Skipping Arch Pacman Package (makepkg/pacman not installed on this host) ==="
fi

bundle_multimedia_and_libs() {
    local prefix="$1" # e.g. $APPDIR/usr or $FP_BUILD/files
    mkdir -p "$prefix/lib/gstreamer-1.0" \
             "$prefix/lib/spa-0.2" \
             "$prefix/share/glib-2.0/schemas"

    local gst_dir=""
    for cand in /usr/lib/gstreamer-1.0 /usr/lib/x86_64-linux-gnu/gstreamer-1.0 /usr/lib64/gstreamer-1.0; do
        if [[ -d "$cand" ]]; then
            gst_dir="$cand"
            break
        fi
    done

    local gst_plugins=(
        libgstcoreelements.so
        libgstapp.so
        libgstvideoconvertscale.so
        libgstautodetect.so
        libgsttypefindfunctions.so
        libgstvideo4linux2.so
        libgstpipewire.so
        libgstlibcamera.so
        libgstjpeg.so
    )
    if [[ -n "$gst_dir" ]]; then
        for p in "${gst_plugins[@]}"; do
            if [[ -e "$gst_dir/$p" ]]; then
                cp -L "$gst_dir/$p" "$prefix/lib/gstreamer-1.0/"
            fi
        done
        for scanner in "$gst_dir/gst-plugin-scanner" /usr/libexec/gstreamer-1.0/gst-plugin-scanner /usr/lib/x86_64-linux-gnu/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner; do
            if [[ -e "$scanner" ]]; then
                cp -L "$scanner" "$prefix/lib/gstreamer-1.0/gst-plugin-scanner"
                break
            fi
        done
    fi

    for spa_base in /usr/lib/spa-0.2 /usr/lib/x86_64-linux-gnu/spa-0.2 /usr/lib64/spa-0.2; do
        if [[ -d "$spa_base" ]]; then
            for spa in support videoconvert v4l2 libcamera videotestsrc control libspa.so; do
                if [[ -e "$spa_base/$spa" ]]; then
                    cp -a "$spa_base/$spa" "$prefix/lib/spa-0.2/"
                fi
            done
            break
        fi
    done

    for lc_lib in /usr/lib/libcamera /usr/lib/x86_64-linux-gnu/libcamera; do
        if [[ -d "$lc_lib" ]]; then
            cp -a "$lc_lib" "$prefix/lib/"
            break
        fi
    done
    if [[ -d "/usr/share/libcamera" ]]; then
        cp -a "/usr/share/libcamera" "$prefix/share/"
    fi
    if [[ -f "/usr/share/glib-2.0/schemas/gschemas.compiled" ]]; then
        cp -L "/usr/share/glib-2.0/schemas/gschemas.compiled" "$prefix/share/glib-2.0/schemas/"
    fi
    if [[ -d "/usr/share/icons/Adwaita/symbolic" ]]; then
        mkdir -p "$prefix/share/icons/Adwaita"
        cp -a "/usr/share/icons/Adwaita/symbolic" "$prefix/share/icons/Adwaita/"
        if [[ -f "/usr/share/icons/Adwaita/index.theme" ]]; then
            cp -L "/usr/share/icons/Adwaita/index.theme" "$prefix/share/icons/Adwaita/"
        fi
    fi

    # Collect shared libraries across main binary + bundled GStreamer/SPA/libcamera plugins
    local scan_targets=("$BIN")
    while IFS= read -r -d '' f; do
        scan_targets+=("$f")
    done < <(find "$prefix/lib/gstreamer-1.0" "$prefix/lib/spa-0.2" "$prefix/lib/libcamera" -type f -name '*.so*' -print0 2>/dev/null || true)

    { ldd "${scan_targets[@]}" 2>/dev/null || true; } | awk '/=> \// {print $3}' | sort -u | while read -r lib; do
        [[ -e "$lib" ]] || continue
        local base
        base="$(basename "$lib")"
        case "$base" in
            libc.so*|libm.so*|libdl.so*|libpthread.so*|librt.so*|ld-linux*|libresolv.so*|libstdc++.so*|libgcc_s.so*|libGL*.so*|libEGL*.so*|libGLES*.so*|libGLdispatch*.so*|libgbm*.so*|libvulkan*.so*|libdrm*.so*|libwayland*.so*|libX11*.so*|libxcb*.so*)
                continue
                ;;
            *)
                cp -L "$lib" "$prefix/lib/$base" 2>/dev/null || true
                ;;
        esac
    done
}

echo "=== 2. Building Linux Type 2 SquashFS AppImage ==="
APPDIR="$WORK_TMP/Cineview.AppDir"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/share/cineview/luts" \
         "$APPDIR/usr/share/applications" "$APPDIR/usr/share/metainfo" \
         "$APPDIR/usr/share/icons/hicolor/scalable/apps" \
         "$APPDIR/usr/share/icons/hicolor/256x256/apps"

cp "$BIN" "$APPDIR/usr/bin/cineview.bin"
chmod 0755 "$APPDIR/usr/bin/cineview.bin"
cp "$ROOT/shared/sensors.json" "$ROOT/shared/lenses.json" "$APPDIR/usr/share/cineview/"
cp "$ROOT/shared/luts/"*.cube "$APPDIR/usr/share/cineview/luts/"
cp "$ROOT/shared/icon.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/io.cineview.Cineview.svg"
cp "$ROOT/shared/icon.svg" "$APPDIR/io.cineview.Cineview.svg"
cp "$ICON_256" "$APPDIR/io.cineview.Cineview.png"
cp "$ICON_256" "$APPDIR/.DirIcon"
cp "$ICON_256" "$APPDIR/usr/share/icons/hicolor/256x256/apps/io.cineview.Cineview.png"
cp "$ROOT/packaging/flatpak/io.cineview.Cineview.desktop" "$APPDIR/io.cineview.Cineview.desktop"
cp "$ROOT/packaging/flatpak/io.cineview.Cineview.desktop" "$APPDIR/usr/share/applications/io.cineview.Cineview.desktop"
cp "$ROOT/packaging/flatpak/io.cineview.Cineview.metainfo.xml" "$APPDIR/usr/share/metainfo/io.cineview.Cineview.metainfo.xml"

cat > "$APPDIR/AppRun" << 'EOF'
#!/usr/bin/env bash
HERE="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="${HERE}/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CINEVIEW_DATA_DIR="${HERE}/usr/share/cineview"
export GST_PLUGIN_SYSTEM_PATH_1_0="${HERE}/usr/lib/gstreamer-1.0"
export GST_PLUGIN_SCANNER="${HERE}/usr/lib/gstreamer-1.0/gst-plugin-scanner"
export SPA_PLUGIN_DIR="${HERE}/usr/lib/spa-0.2"
export LIBCAMERA_IPA_MODULE_PATH="${HERE}/usr/lib/libcamera/ipa"
export GSETTINGS_SCHEMA_DIR="${HERE}/usr/share/glib-2.0/schemas${GSETTINGS_SCHEMA_DIR:+:$GSETTINGS_SCHEMA_DIR}"
export XDG_DATA_DIRS="${HERE}/usr/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec "${HERE}/usr/bin/cineview.bin" "$@"
EOF

bundle_multimedia_and_libs "$APPDIR/usr"
chmod -R u+rwX,go+rX,go-w "$APPDIR"
chmod 0755 "$APPDIR/AppRun" "$APPDIR/usr/bin/cineview.bin"

OUT_APPIMAGE="$ROOT/dist/appimage/Cineview-0.5.0-x86_64.AppImage"
RUNTIME_FILE="$TOOLS_DIR/runtime-x86_64"
if [[ -x "$APPIMAGETOOL" && -f "$RUNTIME_FILE" ]]; then
    ARCH=x86_64 "$APPIMAGETOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RUNTIME_FILE" "$APPDIR" "$OUT_APPIMAGE"
else
    SQFS_PAYLOAD="$WORK_TMP/cineview_appdir.sqfs"
    python3 "$ROOT/packaging/appimage/make_squashfs.py" "$APPDIR" "$SQFS_PAYLOAD"

    STUB_BIN="$WORK_TMP/cineview_type2_runtime"
    STUB_FLAGS=(-O2 -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fPIE -pie -Wl,-z,relro,-z,now)
    OFFSET=0
    for _ in 1 2 3 4; do
        gcc "${STUB_FLAGS[@]}" -DPAYLOAD_OFFSET="${OFFSET}L" "$ROOT/packaging/appimage/type2_runtime.c" -o "$STUB_BIN" -lz
        strip -s "$STUB_BIN"
        RAW_SZ=$(stat -c%s "$STUB_BIN")
        ALIGNED_SZ=$(( (RAW_SZ + 63) & ~63 ))
        if [[ "$ALIGNED_SZ" -eq "$OFFSET" ]]; then
            truncate -s "$ALIGNED_SZ" "$STUB_BIN"
            break
        fi
        OFFSET="$ALIGNED_SZ"
    done

    # Stamp AppImage Type 2 magic bytes ("AI\x02" = 0x41 0x49 0x02) at ELF e_ident[8..10]
    python3 - "$STUB_BIN" << 'PYEOF'
import sys
from pathlib import Path
p = Path(sys.argv[1])
b = bytearray(p.read_bytes())
assert b[:4] == b"\x7fELF", "Runtime binary is not ELF"
b[8:11] = b"AI\x02"
p.write_bytes(b)
PYEOF

    cp "$STUB_BIN" "$OUT_APPIMAGE"
    cat "$SQFS_PAYLOAD" >> "$OUT_APPIMAGE"
    chmod 0755 "$OUT_APPIMAGE"
fi
ls -lh "$OUT_APPIMAGE"

if command -v flatpak >/dev/null 2>&1; then
    echo "=== 3. Building Linux Flatpak Bundle (.flatpak) ==="
    FP_BUILD="$WORK_TMP/fp_build"
    FP_REPO="$WORK_TMP/fp_repo"

    GNOME_BRANCH=""
    for br in 51 50 49 48 47; do
        if [[ -d "/var/lib/flatpak/runtime/org.gnome.Platform/x86_64/$br" ]] || \
           [[ -d "${HOME}/.local/share/flatpak/runtime/org.gnome.Platform/x86_64/$br" ]]; then
            GNOME_BRANCH="$br"
            break
        fi
    done

    if [[ -n "$GNOME_BRANCH" ]]; then
        echo "Using native GTK4/Libadwaita Flatpak runtime: org.gnome.Platform//$GNOME_BRANCH"
        flatpak build-init "$FP_BUILD" io.cineview.Cineview org.gnome.Platform org.gnome.Platform "$GNOME_BRANCH"

        mkdir -p "$FP_BUILD/files/bin" "$FP_BUILD/files/share/cineview/luts" \
                 "$FP_BUILD/files/share/applications" "$FP_BUILD/files/share/metainfo" \
                 "$FP_BUILD/files/share/icons/hicolor/scalable/apps" \
                 "$FP_BUILD/files/share/icons/hicolor/256x256/apps"

        cp "$BIN" "$FP_BUILD/files/bin/cineview.bin"
        chmod 0755 "$FP_BUILD/files/bin/cineview.bin"

        cat > "$FP_BUILD/files/bin/cineview" << 'EOF'
#!/usr/bin/env sh
export CINEVIEW_DATA_DIR="/app/share/cineview"
exec /app/bin/cineview.bin "$@"
EOF
        chmod 0755 "$FP_BUILD/files/bin/cineview"
    else
        FDO_BRANCH="25.08"
        for br in 26.08 25.08 24.08; do
            if [[ -d "/var/lib/flatpak/runtime/org.freedesktop.Platform/x86_64/$br" ]] || \
               [[ -d "${HOME}/.local/share/flatpak/runtime/org.freedesktop.Platform/x86_64/$br" ]]; then
                FDO_BRANCH="$br"
                break
            fi
        done
        echo "Using fallback Flatpak runtime with bundled GTK4 libs: org.freedesktop.Platform//$FDO_BRANCH"
        flatpak build-init "$FP_BUILD" io.cineview.Cineview org.freedesktop.Platform org.freedesktop.Platform "$FDO_BRANCH"

        mkdir -p "$FP_BUILD/files/bin" "$FP_BUILD/files/lib" "$FP_BUILD/files/share/cineview/luts" \
                 "$FP_BUILD/files/share/applications" "$FP_BUILD/files/share/metainfo" \
                 "$FP_BUILD/files/share/icons/hicolor/scalable/apps" \
                 "$FP_BUILD/files/share/icons/hicolor/256x256/apps"

        cp "$BIN" "$FP_BUILD/files/bin/cineview.bin"
        chmod 0755 "$FP_BUILD/files/bin/cineview.bin"

        cat > "$FP_BUILD/files/bin/cineview" << 'EOF'
#!/usr/bin/env sh
export LD_LIBRARY_PATH="/app/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CINEVIEW_DATA_DIR="/app/share/cineview"
export GST_PLUGIN_SYSTEM_PATH_1_0="/app/lib/gstreamer-1.0"
export GST_PLUGIN_SCANNER="/app/lib/gstreamer-1.0/gst-plugin-scanner"
export SPA_PLUGIN_DIR="/app/lib/spa-0.2"
export LIBCAMERA_IPA_MODULE_PATH="/app/lib/libcamera/ipa"
export GSETTINGS_SCHEMA_DIR="/app/share/glib-2.0/schemas${GSETTINGS_SCHEMA_DIR:+:$GSETTINGS_SCHEMA_DIR}"
export XDG_DATA_DIRS="/app/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec /app/bin/cineview.bin "$@"
EOF
        chmod 0755 "$FP_BUILD/files/bin/cineview"
        bundle_multimedia_and_libs "$FP_BUILD/files"
    fi

    cp "$ROOT/shared/sensors.json" "$ROOT/shared/lenses.json" "$FP_BUILD/files/share/cineview/"
    cp "$ROOT/shared/luts/"*.cube "$FP_BUILD/files/share/cineview/luts/"
    cp "$ROOT/shared/icon.svg" "$FP_BUILD/files/share/icons/hicolor/scalable/apps/io.cineview.Cineview.svg"
    cp "$ICON_256" "$FP_BUILD/files/share/icons/hicolor/256x256/apps/io.cineview.Cineview.png"
    cp "$ROOT/packaging/flatpak/io.cineview.Cineview.desktop" "$FP_BUILD/files/share/applications/io.cineview.Cineview.desktop"
    cp "$ROOT/packaging/flatpak/io.cineview.Cineview.metainfo.xml" "$FP_BUILD/files/share/metainfo/io.cineview.Cineview.metainfo.xml"

    chmod -R u+rwX,go+rX,go-w "$FP_BUILD/files"
    chmod 0755 "$FP_BUILD/files/bin/cineview" "$FP_BUILD/files/bin/cineview.bin"

    flatpak build-finish "$FP_BUILD" \
        --socket=wayland \
        --socket=fallback-x11 \
        --share=ipc \
        --device=all \
        --filesystem=xdg-pictures \
        --filesystem=xdg-run/pipewire-0 \
        --command=cineview

    flatpak build-export --disable-sandbox "$FP_REPO" "$FP_BUILD"
    OUT_FLATPAK="$ROOT/dist/flatpak/io.cineview.Cineview.flatpak"
    rm -f "$OUT_FLATPAK"
    flatpak build-bundle "$FP_REPO" "$OUT_FLATPAK" io.cineview.Cineview
    ls -lh "$OUT_FLATPAK"
else
    echo "=== 3. Skipping Linux Flatpak Bundle (flatpak not installed on this host) ==="
fi
