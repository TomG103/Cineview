# Cineview — Cross-Platform Cinema Director's Viewfinder

**Cineview** is a director's viewfinder and cinema framing application for **Arch / CachyOS Linux**, **Windows 10/11**, **Android**, and **iPhone (iOS)**. Inspired by the Blackmagic Camera App, ARRI Camera Companion, and ARRI Artemis Pro, it turns your device's camera into an accurate motion-picture viewfinder.

## Core Features

- **16 Cinema & Film Camera Sensors (`shared/sensors.json`)**:
  - ARRI ALEXA 35 Open Gate (`27.99 × 19.22 mm`), ALEXA Mini LF Open Gate (`36.70 × 25.54 mm`), ALEXA 65 (`54.12 × 25.58 mm`)
  - Blackmagic URSA Cine 12K LF, PYXIS 6K Open Gate, Pocket Cinema Camera 6K Pro
  - RED V-Raptor 8K VV, Komodo-X 6K S35
  - Sony VENICE 2 8.6K, FX6/FX3 Full Frame, Canon EOS C400
  - Super 35mm 4-Perf, 35mm Academy 1.37:1, VistaVision 8-Perf, Super 16mm, IMAX 15/70mm
- **34 Built-In Film Lenses + Custom Lens Creator (`shared/lenses.json`)**:
  - ARRI Signature Primes, Cooke S4/i, Zeiss Master Primes, Panavision C-Series 2x Anamorphic, Atlas Orion 2x Anamorphic, Cooke Anamorphic/i SF 1.8x, Angénieux Optimo Zoom stops.
  - Add custom lenses manually (Brand/Series, Name, Focal Length in mm, Max T-Stop, Anamorphic Squeeze `1.0x / 1.33x / 1.5x / 1.8x / 2.0x`), persisted locally across launches.
- **Accurate Optical Framing, Open Gate & Virtual Wide**:
  - Computes active desqueezed gate width/height, horizontal/vertical FOV, 35mm-equivalent focal length, and live device camera crop ratio.
  - Toggle **Open Gate** to view full sensor height alongside an optional inscribed aspect ratio guide (`2.39:1`, `2.35:1`, `2.00:1`, `1.85:1`, `16:9`, `1.66:1`, `3:2`, `4:3`, `1:1`, `9:16`).
  - Toggle **Surround Context View** with adjustable mask opacity (`0%` to `100%`) and composition **Gridlines** (Rule of Thirds, Crosshair, Golden Ratio, Diagonals, Safe Zones).
  - Automatically engages **Virtual Wide** padding when the simulated cinema lens is wider than your device's physical lens.
- **Live `.cube` 3D LUT Preview & Grading (`shared/luts/`)**:
  - Includes 4 built-in 17×17×17 3D `.cube` LUTs (`Kodak 2383 Print D65`, `Cine Teal & Orange`, `Bleach Bypass Silver`, `Tri-X 400 Noir B&W`).
  - Open any external `.cube` (1D or 3D) file, adjust LUT intensity (`0–100%`), and choose whether to bake the LUT into captured stills.
- **Reference Shutter & Metadata Slate**:
  - Pressing the **Shutter** button (or `Space` on Linux) captures the framed shot and appends a cinema slate below the bottom of the image containing **Shot Name**, **Lens Profile**, **Camera Sensor & Gate**, **Exposure** (`T-Stop`, `Shutter`, `ISO/EI`, `WB`), **LUT & Timestamp**, and **Device Taken On**.

---

## Pre-Built Binaries (`dist/`)

| Platform / Format | Output Artifact | Install / Run |
|---|---|---|
| **Arch Linux (Native Binary)** | `dist/linux/cineview` | `./dist/linux/cineview` |
| **Arch Linux (`pacman` Package)** | `dist/arch/cineview-0.5.0-1-x86_64.pkg.tar.zst` | `sudo pacman -U dist/arch/cineview-0.5.0-1-x86_64.pkg.tar.zst` |
| **Linux Portable AppImage (Type 2 SquashFS)** | `dist/appimage/Cineview-0.5.0-x86_64.AppImage` | Double-click in CachyOS Package Installer / Gear Lever, or `chmod +x Cineview-0.5.0-x86_64.AppImage && ./Cineview-0.5.0-x86_64.AppImage` |
| **Linux Flatpak Bundle** | `dist/flatpak/io.cineview.Cineview.flatpak` | `flatpak install --user dist/flatpak/io.cineview.Cineview.flatpak && flatpak run io.cineview.Cineview` |
| **Windows 10 / 11 (x86_64 Portable)** | `dist/windows/Cineview-0.5.0-x86_64.exe` + `dist/windows/Cineview-0.5.0-Windows-x86_64.zip` | Run `Cineview-0.5.0-x86_64.exe` directly on Windows 10/11 (no installer required) |
| **Android APK (Signed)** | `dist/android/Cineview-0.5.0.apk` | Sideload on Android 8.0+ or `adb install dist/android/Cineview-0.5.0.apk` |
| **iPhone (iOS) Instant Profile** | `dist/ios/Cineview-iPhone.mobileconfig` + `dist/ios/cineview-mobile-https-server.py` | Run `python3 dist/ios/cineview-mobile-https-server.py` on your Linux machine and open the HTTPS URL in iPhone Safari (`Share -> Add to Home Screen`) or install the `.mobileconfig` profile |
| **iPhone (iOS) Xcode / `.ipa`** | `dist/ios/Cineview-Xcode-iOS-Source.tar.gz` + `dist/ios/Cineview-0.5.0-iOS.ipa` | Build on your Mac via `./scripts/build_ios_ipa.sh` (directly on macOS or over LAN SSH from Linux `./scripts/build_ios_ipa.sh user@mac-host`) |

---

## Building Locally (No GitHub Actions Needed)

- **Build All Local Distributions (Linux + Self-Tests + Android APK + iOS Bundles + Windows EXE/ZIP)**: `./scripts/build_all.sh`
  - Add `--mac user@mac-host` to also compile and fetch `dist/ios/Cineview-0.5.0-iOS.ipa` over SSH.
- **Arch Linux Binary**: `make -C linux`
- **Headless Self-Test**: `./dist/linux/cineview --headless-self-test /tmp/cineview_test`
- **Arch Pacman, Type 2 AppImage, & Flatpak**: `./scripts/build_linux_packages.sh`
- **Windows 10 / 11 Portable EXE & ZIP**: `./scripts/build_windows.sh`
- **Android APK (Signed)**: `./scripts/build_android_apk.sh` (auto-downloads standalone Android SDK 34/Build-Tools into `.tools/android-sdk` on first run)
- **iOS WebClip / PWA / Xcode Source**: `./scripts/build_ios_bundle.sh`
- **iOS Native `.ipa`**: `./scripts/build_ios_ipa.sh` (run directly on macOS, or `./scripts/build_ios_ipa.sh user@mac-host` from Linux)

---

## License & Trademarks

Released under the [GNU AGPLv3 License](./LICENSE) — Copyright (c) 2026 Cineview Contributors.

All third-party camera, sensor, lens, and film-stock product or company names referenced in optical profiles and LUT presets (including ARRI, Blackmagic Design, RED, Sony, Canon, Kodak, Cooke, Zeiss, Panavision, Leica, Angénieux, Atlas Lens Co., and IMAX) are trademarks or registered trademarks of their respective owners. They are used solely for nominative technical and optical framing reference; Cineview is an independent open-source project and is not affiliated with, sponsored by, or endorsed by any equipment manufacturer.
