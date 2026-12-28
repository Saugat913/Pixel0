#!/usr/bin/env bash
set -euo pipefail

export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build-ios-sim"
APP="$BUILD/Music.app"
SDK="$(xcrun --sdk iphonesimulator --show-sdk-path)"
CLANG="$(xcrun --sdk iphonesimulator --find clang++)"

mkdir -p "$BUILD/obj" "$APP"

COMMON_FLAGS=(
  -arch arm64
  -isysroot "$SDK"
  -mios-simulator-version-min=16.0
  -O2 -DNDEBUG
  -DPIXELZERO_DEV_HOT_RELOAD=0
  -I"$ROOT/packages/foundation/include"
  -I"$ROOT/packages/testing/include"
  -I"$ROOT/vendor/freetype/include"
  -I"$ROOT/vendor/fonts"
  -I"$ROOT/vendor/harfbuzz/include"
  -I"$ROOT/vendor/stb"
  -I"$ROOT/vendor/lucide"
  -I"$ROOT/examples/music/src"
  -I"$ROOT/examples/music/external/ytmcpp/ytmcpp/include"
  -I"$ROOT/examples/music/external/ytmcpp/ytmcpp/third_party"
  -Wno-missing-field-initializers
)

CXX_SOURCES=(
  "$ROOT/vendor/fonts/google_sans_embedded.cpp"
  "$ROOT/vendor/freetype/freetype.cpp"
  "$ROOT/vendor/harfbuzz/harfbuzz.cpp"
  "$ROOT/packages/foundation/src/app.cpp"
  "$ROOT/packages/foundation/src/render/metal_backend.cpp"
  "$ROOT/packages/foundation/src/render/text_engine.cpp"
  "$ROOT/packages/foundation/src/ui/pipeline.cpp"
  "$ROOT/examples/music/external/ytmcpp/ytmcpp/src/api.cpp"
  "$ROOT/examples/music/external/ytmcpp/ytmcpp/src/parser.cpp"
  "$ROOT/examples/music/external/ytmcpp/ytmcpp/src/session.cpp"
  "$ROOT/examples/music/external/ytmcpp/ytmcpp/src/sha1.cpp"
  "$ROOT/examples/music/external/ytmcpp/ytmcpp/src/ytmusic.cpp"
  "$ROOT/examples/music/src/model/ytmcpp_android_http.cpp"
  "$ROOT/examples/music/src/model/music_db.cpp"
  "$ROOT/examples/music/src/model/lyrics_store.cpp"
  "$ROOT/examples/music/src/model/ytm_api.cpp"
  "$ROOT/examples/music/src/state/player_provider.cpp"
  "$ROOT/examples/music/src/shared_components/album_card.cpp"
  "$ROOT/examples/music/src/shared_components/miniplayer_widget.cpp"
  "$ROOT/examples/music/src/shared_components/track_row.cpp"
  "$ROOT/examples/music/src/features/home/home_screen.cpp"
  "$ROOT/examples/music/src/features/explore/explore_screen.cpp"
  "$ROOT/examples/music/src/features/search/search_screen.cpp"
  "$ROOT/examples/music/src/features/library/library_screen.cpp"
  "$ROOT/examples/music/src/features/artist/artist_screen.cpp"
  "$ROOT/examples/music/src/features/album/album_screen.cpp"
  "$ROOT/examples/music/src/features/playlist/playlist_screen.cpp"
  "$ROOT/examples/music/src/features/player/now_playing_sheet.cpp"
  "$ROOT/examples/music/src/features/onboarding/onboarding_screen.cpp"
  "$ROOT/examples/music/src/features/settings/settings_screen.cpp"
  "$ROOT/examples/music/src/main.cpp"
)

OBJS=()
echo "=== Compiling C++23 sources for iOS Simulator (arm64) ==="
for src in "${CXX_SOURCES[@]}"; do
  base="$(basename "$src" .cpp)"
  obj="$BUILD/obj/${base}.o"
  OBJS+=("$obj")
  "$CLANG" -std=c++23 "${COMMON_FLAGS[@]}" -c "$src" -o "$obj" &
done

echo "=== Compiling Objective-C++ iOS Metal/CoreText/UIKit host ==="
IOS_OBJ="$BUILD/obj/ios_host.o"
OBJS+=("$IOS_OBJ")
"$CLANG" -std=c++23 -x objective-c++ -fobjc-arc "${COMMON_FLAGS[@]}" -c "$ROOT/packages/foundation/src/platform/ios_host.mm" -o "$IOS_OBJ" &

wait

echo "=== Linking Music.app ==="
"$CLANG" -arch arm64 -isysroot "$SDK" -mios-simulator-version-min=16.0 \
  "${OBJS[@]}" \
  -framework UIKit -framework Foundation -framework Metal -framework MetalKit \
  -framework CoreGraphics -framework CoreText -framework QuartzCore \
  -framework AVFoundation -framework CoreMedia -framework MediaPlayer \
  -framework WebKit -framework UniformTypeIdentifiers -lsqlite3 \
  -o "$APP/Music"

# Copy pre-optimized full-bleed iOS AppIcon PNGs from Assets.xcassets (or fallback to sips from app.toml)
APPICON_DIR="$ROOT/examples/music/ios/Assets.xcassets/AppIcon.appiconset"
LOGO_REL="$(awk -F'"' '/^\[icon\]/{in_i=1;next} /^\[/{in_i=0} in_i && /source/{print $2; exit}' "$ROOT/examples/music/app.toml" 2>/dev/null || true)"
[ -z "$LOGO_REL" ] && LOGO_REL="logo.png"
LOGO_SRC="$ROOT/examples/music/$LOGO_REL"
if [ -f "$APPICON_DIR/AppIcon-1024.png" ]; then
  echo "=== Packaging full-bleed iOS AppIcon from Assets.xcassets ==="
  cp "$APPICON_DIR/AppIcon-60@3x.png" "$APP/AppIcon60x60@3x.png"
  cp "$APPICON_DIR/AppIcon-60@2x.png" "$APP/AppIcon60x60@2x.png"
  cp "$APPICON_DIR/AppIcon-76@2x.png" "$APP/AppIcon76x76@2x.png"
  cp "$APPICON_DIR/AppIcon-1024.png"  "$APP/AppIcon1024x1024.png"
elif [ -f "$LOGO_SRC" ]; then
  echo "=== Generating iOS AppIcon from app.toml ($LOGO_REL) ==="
  sips -s format png -z 180 180 "$LOGO_SRC" --out "$APP/AppIcon60x60@3x.png" >/dev/null
  sips -s format png -z 120 120 "$LOGO_SRC" --out "$APP/AppIcon60x60@2x.png" >/dev/null
  sips -s format png -z 152 152 "$LOGO_SRC" --out "$APP/AppIcon76x76@2x.png" >/dev/null
  sips -s format png -z 1024 1024 "$LOGO_SRC" --out "$APP/AppIcon1024x1024.png" >/dev/null
fi
if [ -f "$LOGO_SRC" ]; then
  sips -s format png -z 360 360 "$LOGO_SRC" --out "$APP/SplashLogo@3x.png" >/dev/null
  sips -s format png -z 240 240 "$LOGO_SRC" --out "$APP/SplashLogo@2x.png" >/dev/null
fi

cat > "$APP/Info.plist" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleDisplayName</key><string>Music</string>
  <key>CFBundleExecutable</key><string>Music</string>
  <key>CFBundleIdentifier</key><string>com.pixelzero.pixel0music</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>Music</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleIcons</key>
  <dict>
    <key>CFBundlePrimaryIcon</key>
    <dict>
      <key>CFBundleIconFiles</key>
      <array><string>AppIcon60x60</string></array>
    </dict>
  </dict>
  <key>LSRequiresIPhoneOS</key><true/>
  <key>UIUserInterfaceStyle</key><string>Dark</string>
  <key>UIApplicationSupportsIndirectInputEvents</key><true/>
  <key>UIApplicationSceneManifest</key>
  <dict>
    <key>UIApplicationSupportsMultipleScenes</key><false/>
    <key>UISceneConfigurations</key>
    <dict>
      <key>UIWindowSceneSessionRoleApplication</key>
      <array>
        <dict>
          <key>UISceneConfigurationName</key><string>Default Configuration</string>
          <key>UISceneDelegateClassName</key><string>PixelZeroSceneDelegate</string>
        </dict>
      </array>
    </dict>
  </dict>
  <key>UILaunchScreen</key>
  <dict>
    <key>UIImageName</key><string>SplashLogo</string>
    <key>UIImageRespectsSafeAreaInsets</key><true/>
  </dict>
  <key>UIBackgroundModes</key>
  <array><string>audio</string></array>
  <key>UISupportedInterfaceOrientations</key>
  <array>
    <string>UIInterfaceOrientationPortrait</string>
    <string>UIInterfaceOrientationLandscapeLeft</string>
    <string>UIInterfaceOrientationLandscapeRight</string>
  </array>
  <key>NSAppTransportSecurity</key>
  <dict><key>NSAllowsArbitraryLoads</key><true/></dict>
</dict>
</plist>
EOF

codesign --force --sign - "$APP"
echo "=== Built iOS Simulator App: $APP ==="
