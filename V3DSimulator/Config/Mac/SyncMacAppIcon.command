#!/bin/bash
# Converts Build/Mac/Application.icns into UE 5.8's native macOS Assets.xcassets/AppIcon.appiconset
# so Xcode's actool compiles the project icon directly into Assets.car and AppIcon.icns.

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
ICON_SRC="$PROJECT_DIR/Build/Mac/Application.icns"

if [ ! -f "$ICON_SRC" ]; then
    echo "[SyncMacAppIcon] No Build/Mac/Application.icns found; skipping."
    exit 0
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

ICONSET_DIR="$TMP_DIR/AppIcon.iconset"
/usr/bin/iconutil -c iconset -o "$ICONSET_DIR" "$ICON_SRC"

write_xcassets() {
    local TARGET_XCASSETS="$1"
    local APPICONSET="$TARGET_XCASSETS/AppIcon.appiconset"
    mkdir -p "$APPICONSET"
    cp -f "$ICONSET_DIR"/*.png "$APPICONSET/" 2>/dev/null || true

    cat > "$TARGET_XCASSETS/Contents.json" << 'JSONEOF'
{
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSONEOF

    cat > "$APPICONSET/Contents.json" << 'JSONEOF'
{
  "images" : [
    { "filename" : "icon_16x16.png",      "idiom" : "mac", "scale" : "1x", "size" : "16x16" },
    { "filename" : "icon_16x16@2x.png",   "idiom" : "mac", "scale" : "2x", "size" : "16x16" },
    { "filename" : "icon_32x32.png",      "idiom" : "mac", "scale" : "1x", "size" : "32x32" },
    { "filename" : "icon_32x32@2x.png",   "idiom" : "mac", "scale" : "2x", "size" : "32x32" },
    { "filename" : "icon_128x128.png",    "idiom" : "mac", "scale" : "1x", "size" : "128x128" },
    { "filename" : "icon_128x128@2x.png", "idiom" : "mac", "scale" : "2x", "size" : "128x128" },
    { "filename" : "icon_256x256.png",    "idiom" : "mac", "scale" : "1x", "size" : "256x256" },
    { "filename" : "icon_256x256@2x.png", "idiom" : "mac", "scale" : "2x", "size" : "256x256" },
    { "filename" : "icon_512x512.png",    "idiom" : "mac", "scale" : "1x", "size" : "512x512" },
    { "filename" : "icon_512x512@2x.png", "idiom" : "mac", "scale" : "2x", "size" : "512x512" }
  ],
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSONEOF
}

write_xcassets "$PROJECT_DIR/Build/Mac/Resources/Assets.xcassets"
write_xcassets "$PROJECT_DIR/Config/Mac/Resources/Assets.xcassets"

mkdir -p "$PROJECT_DIR/Build/Mac/Resources/Graphics"
cp -f "$ICON_SRC" "$PROJECT_DIR/Build/Mac/Resources/Graphics/AppIcon.icns"

echo "[SyncMacAppIcon] Synced Build/Mac/Application.icns -> Assets.xcassets/AppIcon.appiconset"
