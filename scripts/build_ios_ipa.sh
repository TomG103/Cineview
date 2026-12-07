#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

print_usage() {
    cat << 'EOF'
Cineview iOS .ipa Builder (No GitHub Actions Required)

MODE A — Run from this Linux machine over LAN SSH to your Mac:
  ./scripts/build_ios_ipa.sh [-p <ssh-port>] <user@mac-hostname-or-ip>
  MAC_HOST=user@mac.local ./scripts/build_ios_ipa.sh

MODE B — Run directly on your Mac (inside the repo or extracted Xcode tarball):
  ./build_ios_ipa.sh
  IOS_TEAM_ID=YOURTEAMID ./build_ios_ipa.sh   # Optional: Apple Developer signing

Output:
  dist/ios/Cineview-1.0.0-iOS.ipa (or ./Cineview-1.0.0-iOS.ipa when standalone)
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    print_usage
    exit 0
fi

OS_NAME="$(uname -s)"

if [[ "$OS_NAME" == "Darwin" ]]; then
    export PATH="/Applications/Xcode.app/Contents/Developer/usr/bin:/usr/bin:/bin:/usr/sbin:/sbin:$PATH"

    if ! command -v xcodebuild >/dev/null 2>&1; then
        echo "Error: xcodebuild not found. Install Xcode and run 'sudo xcode-select -s /Applications/Xcode.app/Contents/Developer'." >&2
        exit 1
    fi

    IOS_DIR=""
    OUT_DIR="$PWD"
    if [[ -d "$ROOT/ios/Cineview.xcodeproj" ]]; then
        IOS_DIR="$ROOT/ios"
        OUT_DIR="$ROOT/dist/ios"
        if [[ -d "$ROOT/web-core" ]]; then
            rm -rf "$IOS_DIR/Cineview/www"
            mkdir -p "$IOS_DIR/Cineview/www"
            cp -R "$ROOT/web-core/." "$IOS_DIR/Cineview/www/"
        fi
    elif [[ -d "$SCRIPT_DIR/ios/Cineview.xcodeproj" ]]; then
        IOS_DIR="$SCRIPT_DIR/ios"
        OUT_DIR="$SCRIPT_DIR"
    elif [[ -d "$PWD/ios/Cineview.xcodeproj" ]]; then
        IOS_DIR="$PWD/ios"
        OUT_DIR="$PWD"
    elif [[ -d "$PWD/Cineview.xcodeproj" ]]; then
        IOS_DIR="$PWD"
        OUT_DIR="$PWD"
    else
        echo "Error: Could not find ios/Cineview.xcodeproj" >&2
        exit 1
    fi

    mkdir -p "$OUT_DIR"
    OUT_IPA="$OUT_DIR/Cineview-1.0.0-iOS.ipa"
    BUILD_TMP="$(mktemp -d -t cineview_ios_xcode_build.XXXXXX)"
    trap 'rm -rf "$BUILD_TMP"' EXIT
    mkdir -p "$BUILD_TMP/Payload"

    echo "=== Building iOS App with xcodebuild ==="
    if [[ -n "${IOS_TEAM_ID:-}" ]]; then
        xcodebuild -project "$IOS_DIR/Cineview.xcodeproj" \
            -scheme Cineview \
            -configuration Release \
            -sdk iphoneos \
            -derivedDataPath "$BUILD_TMP/derived" \
            DEVELOPMENT_TEAM="$IOS_TEAM_ID" \
            CODE_SIGN_STYLE=Automatic \
            -allowProvisioningUpdates \
            build
    else
        xcodebuild -project "$IOS_DIR/Cineview.xcodeproj" \
            -scheme Cineview \
            -configuration Release \
            -sdk iphoneos \
            -derivedDataPath "$BUILD_TMP/derived" \
            CODE_SIGNING_ALLOWED=NO \
            CODE_SIGNING_REQUIRED=NO \
            CODE_SIGNING_IDENTITY="" \
            EXPANDED_CODE_SIGN_IDENTITY="" \
            AD_HOC_CODE_SIGNING_ALLOWED=YES \
            build
    fi

    APP_PATH="$BUILD_TMP/derived/Build/Products/Release-iphoneos/Cineview.app"
    if [[ ! -d "$APP_PATH" ]]; then
        echo "Error: Built app not found at $APP_PATH" >&2
        exit 1
    fi

    cp -R "$APP_PATH" "$BUILD_TMP/Payload/"
    if [[ -z "${IOS_TEAM_ID:-}" ]]; then
        codesign --force --deep --sign - "$BUILD_TMP/Payload/Cineview.app"
    fi

    rm -f "$OUT_IPA"
    ditto -c -k --sequesterRsrc --keepParent "$BUILD_TMP/Payload" "$OUT_IPA"
    echo "iOS IPA built successfully: $OUT_IPA"
    ls -lh "$OUT_IPA"
    exit 0
fi

# --- Remote SSH Mode from Linux ---
SSH_PORT="${MAC_PORT:-22}"
MAC_TARGET="${MAC_HOST:-}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        -p|--port)
            SSH_PORT="${2:-22}"
            shift 2
            ;;
        *)
            MAC_TARGET="$1"
            shift
            ;;
    esac
done

if [[ -z "$MAC_TARGET" ]]; then
    print_usage
    exit 0
fi

echo "=== [1/4] Refreshing local iOS Xcode source tarball ==="
"$ROOT/scripts/build_ios_bundle.sh"

SRC_TAR="$ROOT/dist/ios/Cineview-Xcode-iOS-Source.tar.gz"
OUT_IPA="$ROOT/dist/ios/Cineview-1.0.0-iOS.ipa"

if [[ -n "${IOS_TEAM_ID:-}" && ! "$IOS_TEAM_ID" =~ ^[A-Za-z0-9]{10}$ ]]; then
    echo "Error: IOS_TEAM_ID must be a 10-character alphanumeric Apple Team ID." >&2
    exit 1
fi

REMOTE_DIR="$(ssh -p "$SSH_PORT" "$MAC_TARGET" "mktemp -d /tmp/cineview_ios_remote.XXXXXX")"

echo "=== [2/4] Uploading Xcode project to $MAC_TARGET:$REMOTE_DIR ==="
scp -P "$SSH_PORT" "$SRC_TAR" "$SCRIPT_DIR/build_ios_ipa.sh" "$MAC_TARGET:$REMOTE_DIR/"

echo "=== [3/4] Running xcodebuild remotely on $MAC_TARGET ==="
TEAM_ENV=""
if [[ -n "${IOS_TEAM_ID:-}" ]]; then
    TEAM_ENV="IOS_TEAM_ID='$IOS_TEAM_ID'"
fi
ssh -p "$SSH_PORT" "$MAC_TARGET" "
    set -euo pipefail
    cd '$REMOTE_DIR'
    tar -xzf Cineview-Xcode-iOS-Source.tar.gz
    chmod +x build_ios_ipa.sh
    $TEAM_ENV ./build_ios_ipa.sh
"

echo "=== [4/4] Retrieving Cineview-1.0.0-iOS.ipa ==="
scp -P "$SSH_PORT" "$MAC_TARGET:$REMOTE_DIR/Cineview-1.0.0-iOS.ipa" "$OUT_IPA"
ssh -p "$SSH_PORT" "$MAC_TARGET" "rm -rf '$REMOTE_DIR'" || true

echo "iOS IPA retrieved successfully: $OUT_IPA"
ls -lh "$OUT_IPA"
