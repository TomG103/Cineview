#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${1:-$ROOT/.tools}"
APPIMAGETOOL="$TOOLS_DIR/appimagetool-x86_64.AppImage"
BIN="$ROOT/dist/linux/cineview"

make -C "$ROOT/linux"

mkdir -p "$ROOT/dist/arch" "$ROOT/dist/appimage" "$ROOT/dist/flatpak"

echo "=== 1. Building Arch Linux Pacman Package (.pkg.tar.zst) ==="
PKG_TMP="/tmp/cineview_arch_pkg"
rm -rf "$PKG_TMP"
mkdir -p "$PKG_TMP/src/cineview-src"
cp -a "$ROOT/linux" "$ROOT/shared" "$ROOT/packaging" "$ROOT/dist" "$PKG_TMP/src/cineview-src/"
sed 's/^build()/build() {\n    return 0\n}\n_unused_build()/' "$ROOT/packaging/arch/PKGBUILD" > "$PKG_TMP/PKGBUILD"
(
    cd "$PKG_TMP"
    PKGDEST="$ROOT/dist/arch" makepkg -e -f -d --nodeps
)
ls -lh "$ROOT/dist/arch/"

bundle_multimedia_and_libs() {
    local prefix="$1" # e.g. $APPDIR/usr or $FP_BUILD/files
    mkdir -p "$prefix/lib/gstreamer-1.0" \
             "$prefix/lib/spa-0.2" \
             "$prefix/share/glib-2.0/schemas"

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
    for p in "${gst_plugins[@]}"; do
        if [[ -e "/usr/lib/gstreamer-1.0/$p" ]]; then
            cp -L "/usr/lib/gstreamer-1.0/$p" "$prefix/lib/gstreamer-1.0/"
        fi
    done
    if [[ -e "/usr/lib/gstreamer-1.0/gst-plugin-scanner" ]]; then
        cp -L "/usr/lib/gstreamer-1.0/gst-plugin-scanner" "$prefix/lib/gstreamer-1.0/"
    fi

    for spa in support videoconvert v4l2 libcamera videotestsrc control libspa.so; do
        if [[ -e "/usr/lib/spa-0.2/$spa" ]]; then
            cp -a "/usr/lib/spa-0.2/$spa" "$prefix/lib/spa-0.2/"
        fi
    done

    if [[ -d "/usr/lib/libcamera" ]]; then
        cp -a "/usr/lib/libcamera" "$prefix/lib/"
    fi
    if [[ -d "/usr/share/libcamera" ]]; then
        cp -a "/usr/share/libcamera" "$prefix/share/"
    fi
    if [[ -f "/usr/share/glib-2.0/schemas/gschemas.compiled" ]]; then
        cp -L "/usr/share/glib-2.0/schemas/gschemas.compiled" "$prefix/share/glib-2.0/schemas/"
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

echo "=== 2. Building Linux AppImage ==="
APPDIR="/tmp/Cineview.AppDir"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/share/cineview/luts" \
         "$APPDIR/usr/share/applications" "$APPDIR/usr/share/metainfo" \
         "$APPDIR/usr/share/icons/hicolor/scalable/apps"

cp "$BIN" "$APPDIR/usr/bin/cineview.bin"
chmod +x "$APPDIR/usr/bin/cineview.bin"
cp "$ROOT/shared/sensors.json" "$ROOT/shared/lenses.json" "$APPDIR/usr/share/cineview/"
cp "$ROOT/shared/luts/"*.cube "$APPDIR/usr/share/cineview/luts/"
cp "$ROOT/shared/icon.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/io.cineview.Cineview.svg"
python3 - "$ROOT/shared/icon.svg" "$APPDIR/io.cineview.Cineview.png" << 'PYEOF'
import sys
import gi
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf
pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(sys.argv[1], 256, 256, True)
pb.savev(sys.argv[2], "png", [], [])
PYEOF
cp "$APPDIR/io.cineview.Cineview.png" "$APPDIR/.DirIcon"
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
exec "${HERE}/usr/bin/cineview.bin" "$@"
EOF
chmod +x "$APPDIR/AppRun"

bundle_multimedia_and_libs "$APPDIR/usr"

OUT_APPIMAGE="$ROOT/dist/appimage/Cineview-1.0.0-x86_64.AppImage"
RUNTIME_FILE="$TOOLS_DIR/runtime-x86_64"
if [[ -x "$APPIMAGETOOL" && -f "$RUNTIME_FILE" ]]; then
    ARCH=x86_64 "$APPIMAGETOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RUNTIME_FILE" "$APPDIR" "$OUT_APPIMAGE"
else
    echo "appimagetool missing, building C self-extracting AppImage fallback"
    TAR_PAYLOAD="/tmp/cineview_appdir.tar.gz"
    tar -czf "$TAR_PAYLOAD" -C "$APPDIR" .
    gcc -O2 "$ROOT/packaging/appimage/selfextract_stub.c" -o /tmp/cineview_stub
    STUB_SZ=$(stat -c%s /tmp/cineview_stub)
    OFFSET=$((STUB_SZ + 1))
    sed "s/__OFFSET__/$OFFSET/" "$ROOT/packaging/appimage/selfextract_stub.c" > /tmp/cineview_stub_off.c
    gcc -O2 /tmp/cineview_stub_off.c -o /tmp/cineview_stub
    STUB_SZ2=$(stat -c%s /tmp/cineview_stub)
    OFFSET2=$((STUB_SZ2 + 1))
    sed "s/__OFFSET__/$OFFSET2/" "$ROOT/packaging/appimage/selfextract_stub.c" > /tmp/cineview_stub_off.c
    gcc -O2 /tmp/cineview_stub_off.c -o "$OUT_APPIMAGE"
    cat "$TAR_PAYLOAD" >> "$OUT_APPIMAGE"
    chmod +x "$OUT_APPIMAGE"
fi
ls -lh "$OUT_APPIMAGE"

echo "=== 3. Building Linux Flatpak Bundle (.flatpak) ==="
FP_BUILD="/tmp/cineview_fp_build"
FP_REPO="/tmp/cineview_fp_repo"
rm -rf "$FP_BUILD" "$FP_REPO"

flatpak build-init "$FP_BUILD" io.cineview.Cineview org.freedesktop.Platform org.freedesktop.Platform 26.08

mkdir -p "$FP_BUILD/files/bin" "$FP_BUILD/files/lib" "$FP_BUILD/files/share/cineview/luts" \
         "$FP_BUILD/files/share/applications" "$FP_BUILD/files/share/metainfo" \
         "$FP_BUILD/files/share/icons/hicolor/scalable/apps"

cp "$BIN" "$FP_BUILD/files/bin/cineview.bin"
chmod +x "$FP_BUILD/files/bin/cineview.bin"

cat > "$FP_BUILD/files/bin/cineview" << 'EOF'
#!/usr/bin/env sh
export LD_LIBRARY_PATH="/app/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CINEVIEW_DATA_DIR="/app/share/cineview"
export GST_PLUGIN_SYSTEM_PATH_1_0="/app/lib/gstreamer-1.0"
export GST_PLUGIN_SCANNER="/app/lib/gstreamer-1.0/gst-plugin-scanner"
export SPA_PLUGIN_DIR="/app/lib/spa-0.2"
export LIBCAMERA_IPA_MODULE_PATH="/app/lib/libcamera/ipa"
export GSETTINGS_SCHEMA_DIR="/app/share/glib-2.0/schemas${GSETTINGS_SCHEMA_DIR:+:$GSETTINGS_SCHEMA_DIR}"
exec /app/bin/cineview.bin "$@"
EOF
chmod +x "$FP_BUILD/files/bin/cineview"

cp "$ROOT/shared/sensors.json" "$ROOT/shared/lenses.json" "$FP_BUILD/files/share/cineview/"
cp "$ROOT/shared/luts/"*.cube "$FP_BUILD/files/share/cineview/luts/"
cp "$ROOT/shared/icon.svg" "$FP_BUILD/files/share/icons/hicolor/scalable/apps/io.cineview.Cineview.svg"
cp "$ROOT/packaging/flatpak/io.cineview.Cineview.desktop" "$FP_BUILD/files/share/applications/io.cineview.Cineview.desktop"
cp "$ROOT/packaging/flatpak/io.cineview.Cineview.metainfo.xml" "$FP_BUILD/files/share/metainfo/io.cineview.Cineview.metainfo.xml"

bundle_multimedia_and_libs "$FP_BUILD/files"

flatpak build-finish "$FP_BUILD" \
    --no-exports \
    --socket=wayland \
    --socket=fallback-x11 \
    --share=ipc \
    --device=all \
    --filesystem=xdg-pictures \
    --filesystem=xdg-run/pipewire-0 \
    --command=cineview

mkdir -p "$FP_BUILD/export/share/applications" \
         "$FP_BUILD/export/share/icons/hicolor/scalable/apps" \
         "$FP_BUILD/export/share/metainfo"
cp "$FP_BUILD/files/share/applications/"* "$FP_BUILD/export/share/applications/"
cp "$FP_BUILD/files/share/icons/hicolor/scalable/apps/"* "$FP_BUILD/export/share/icons/hicolor/scalable/apps/"
cp "$FP_BUILD/files/share/metainfo/"* "$FP_BUILD/export/share/metainfo/"

flatpak build-export --disable-sandbox "$FP_REPO" "$FP_BUILD"
OUT_FLATPAK="$ROOT/dist/flatpak/io.cineview.Cineview.flatpak"
flatpak build-bundle "$FP_REPO" "$OUT_FLATPAK" io.cineview.Cineview
ls -lh "$OUT_FLATPAK"
