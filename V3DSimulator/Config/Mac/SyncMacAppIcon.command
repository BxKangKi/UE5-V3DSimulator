#!/bin/bash
# Converts the project icon into UE 5.8's native macOS Assets.xcassets/AppIcon.appiconset
# so Xcode's actool compiles the project icon directly into Assets.car and AppIcon.icns.

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
ICON_SRC="$PROJECT_DIR/Build/Mac/Application.icns"

if [ ! -f "$ICON_SRC" ]; then
    ICON_SRC="$PROJECT_DIR/Config/Icons/V3DSimulator.icns"
fi
if [ ! -f "$ICON_SRC" ]; then
    echo "[SyncMacAppIcon] No project icon found; skipping."
    exit 0
fi

# An unchanged icon with complete generated catalogs requires no conversion on incremental builds.
GENERATED_ICON="$PROJECT_DIR/Build/Mac/Resources/Graphics/AppIcon.icns"
catalog_complete() {
    local catalog="$1" size scale
    [ -s "$catalog/Contents.json" ] && [ -s "$catalog/AppIcon.appiconset/Contents.json" ] || return 1
    for size in 16 32 128 256 512; do
        for scale in "" "@2x"; do
            [ -s "$catalog/AppIcon.appiconset/icon_${size}x${size}${scale}.png" ] || return 1
        done
    done
}
if cmp -s "$ICON_SRC" "$GENERATED_ICON" &&
    catalog_complete "$PROJECT_DIR/Build/Mac/Resources/Assets.xcassets" &&
    catalog_complete "$PROJECT_DIR/Config/Mac/Resources/Assets.xcassets"; then
    exit 0
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

ICONSET_DIR="$TMP_DIR/AppIcon.iconset"
/usr/bin/iconutil -c iconset -o "$ICONSET_DIR" "$ICON_SRC"
# An ICNS can represent a resolution only once even when Xcode requests both 1x
# and 2x names for it. Generate any missing slot from the largest decoded image.
largest=""
for image in icon_512x512@2x icon_512x512 icon_256x256@2x icon_256x256 icon_128x128 icon_32x32 icon_16x16; do
    if [ -s "$ICONSET_DIR/$image.png" ]; then largest="$ICONSET_DIR/$image.png"; break; fi
done
[ -n "$largest" ] || { echo "[SyncMacAppIcon] Cannot decode project icon" >&2; exit 1; }
for size in 16 32 128 256 512; do
    for scale in 1 2; do
        suffix=""
        if [ "$scale" -eq 2 ]; then suffix="@2x"; fi
        target="$ICONSET_DIR/icon_${size}x${size}${suffix}.png"
        if [ ! -s "$target" ]; then
            pixels=$((size * scale))
            /usr/bin/sips -z "$pixels" "$pixels" "$largest" --out "$target" >/dev/null
        fi
    done
done

write_xcassets() {
    local TARGET_XCASSETS="$1"
    local APPICONSET="$TARGET_XCASSETS/AppIcon.appiconset"
    mkdir -p "$APPICONSET"
    cp -f "$ICONSET_DIR"/*.png "$APPICONSET/"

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

echo "[SyncMacAppIcon] Updated macOS app icon catalogs"
