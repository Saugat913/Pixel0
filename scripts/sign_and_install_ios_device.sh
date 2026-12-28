#!/usr/bin/env bash
set -euo pipefail

export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
DEVICE_ID="${1:-}"
BUNDLE_ID="${2:-com.pixelzero.pixel0music}"

if [ -z "$DEVICE_ID" ]; then
  echo "Usage: $0 <DEVICE_UDID> [BUNDLE_ID]"
  xcrun devicectl list devices
  exit 1
fi

REAL_APP="$(cd "$(dirname "$0")/.." && pwd)/build-ios-device/Music.app"
HELPER="$(cd "$(dirname "$0")/.." && pwd)/build-ios-device/ProvisionHelper"
mkdir -p "$HELPER"

PROF="$(find ~/Library/Developer/Xcode/UserData/Provisioning\ Profiles ~/Library/MobileDevice/Provisioning\ Profiles -name '*.mobileprovision' 2>/dev/null | head -n 1 || true)"
if [ -z "$PROF" ]; then
  echo "ERROR: No .mobileprovision profile found!"
  exit 1
fi

SIGN_HASH="$(security find-identity -p codesigning | awk '/Apple Development/{print $2; exit}')"
echo "=== Signing $REAL_APP with $SIGN_HASH using profile $(basename "$PROF") ==="

cp "$PROF" "$REAL_APP/embedded.mobileprovision"
security cms -D -i "$REAL_APP/embedded.mobileprovision" > "$HELPER/profile.plist"
/usr/libexec/PlistBuddy -x -c "Print :Entitlements" "$HELPER/profile.plist" > "$HELPER/entitlements.plist"

codesign --force --sign "$SIGN_HASH" \
  --entitlements "$HELPER/entitlements.plist" \
  --timestamp=none --generate-entitlement-der "$REAL_APP"
codesign --verify --deep --strict "$REAL_APP"

echo "=== Installing Music onto Physical iPhone 12 ($DEVICE_ID) ==="
xcrun devicectl device install app --device "$DEVICE_ID" "$REAL_APP"

echo "=== Launching Music on Physical iPhone 12 ==="
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID" || true
echo "IPHONE12_LIVE_OK"
