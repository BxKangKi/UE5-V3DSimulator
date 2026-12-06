#!/bin/bash
# Converts the project icon into UE 5.8's native macOS Assets.xcassets/AppIcon.appiconset
# so Xcode's actool compiles the project icon directly into Assets.car and AppIcon.icns.

set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
ICON_SRC="$PROJECT_DIR/Build/Mac/Application.icns"

if [[ ! -f "$ICON_SRC" ]]; then
    ICON_SRC="$PROJECT_DIR/Config/Icons/V3DSimulator.icns"
fi
if [[ ! -f "$ICON_SRC" ]]; then
    echo "[SyncMacAppIcon] No project icon found; skipping."
    exit 0
fi

BUILD_XCASSETS="$PROJECT_DIR/Build/Mac/Resources/Assets.xcassets"
CONFIG_XCASSETS="$PROJECT_DIR/Config/Mac/Resources/Assets.xcassets"
GENERATED_ICON="$PROJECT_DIR/Build/Mac/Resources/Graphics/AppIcon.icns"

ICON_FILES=(
    "icon_16x16.png"
    "icon_16x16@2x.png"
    "icon_32x32.png"
    "icon_32x32@2x.png"
    "icon_128x128.png"
    "icon_128x128@2x.png"
    "icon_256x256.png"
    "icon_256x256@2x.png"
    "icon_512x512.png"
    "icon_512x512@2x.png"
)

catalog_complete() {
    local catalog="$1" file
    [[ -s "$catalog/Contents.json" && -s "$catalog/AppIcon.appiconset/Contents.json" ]] || return 1
    for file in "${ICON_FILES[@]}"; do
        [[ -s "$catalog/AppIcon.appiconset/$file" ]] || return 1
    done
}

# An unchanged icon with complete generated catalogs requires no conversion on incremental builds.
if cmp -s "$ICON_SRC" "$GENERATED_ICON" &&
    catalog_complete "$BUILD_XCASSETS" &&
    catalog_complete "$CONFIG_XCASSETS"; then
    exit 0
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

ICONSET_DIR="$TMP_DIR/AppIcon.iconset"
/usr/bin/iconutil -c iconset -o "$ICONSET_DIR" "$ICON_SRC"

# Find the largest decoded PNG in descending resolution order.
largest=""
for image in \
    icon_512x512@2x icon_512x512 \
    icon_256x256@2x icon_256x256 \
    icon_128x128@2x icon_128x128 \
    icon_32x32@2x icon_32x32 \
    icon_16x16@2x icon_16x16; do
    if [[ -s "$ICONSET_DIR/$image.png" ]]; then
        largest="$ICONSET_DIR/$image.png"
        break
    fi
done
[[ -n "$largest" ]] || { echo "[SyncMacAppIcon] Cannot decode project icon" >&2; exit 1; }

# Phase 1: Generate each missing unique pixel resolution in parallel.
ensure_resolution() {
    local primary="$1" twin="$2" pixels="$3"
    if [[ -s "$primary" ]] || [[ -n "$twin" && -s "$twin" ]]; then
        return 0
    fi
    /usr/bin/sips -z "$pixels" "$pixels" "$largest" --out "$primary" >/dev/null &
    sips_pids+=("$!")
}

sips_pids=()
ensure_resolution "$ICONSET_DIR/icon_16x16.png"    ""                                 16
ensure_resolution "$ICONSET_DIR/icon_32x32.png"    "$ICONSET_DIR/icon_16x16@2x.png"   32
ensure_resolution "$ICONSET_DIR/icon_32x32@2x.png" ""                                 64
ensure_resolution "$ICONSET_DIR/icon_128x128.png"  ""                                 128
ensure_resolution "$ICONSET_DIR/icon_256x256.png"  "$ICONSET_DIR/icon_128x128@2x.png" 256
ensure_resolution "$ICONSET_DIR/icon_512x512.png"  "$ICONSET_DIR/icon_256x256@2x.png" 512
ensure_resolution "$ICONSET_DIR/icon_512x512@2x.png" ""                               1024

if [[ ${#sips_pids[@]} -gt 0 ]]; then
    for pid in "${sips_pids[@]}"; do
        wait "$pid"
    done
fi

# Phase 2: Copy identical pixel dimensions between 1x/2x twin slots.
sync_twin() {
    local a="$1" b="$2"
    if [[ ! -s "$a" && -s "$b" ]]; then
        cp -f "$b" "$a"
    elif [[ ! -s "$b" && -s "$a" ]]; then
        cp -f "$a" "$b"
    fi
}

sync_twin "$ICONSET_DIR/icon_32x32.png"  "$ICONSET_DIR/icon_16x16@2x.png"
sync_twin "$ICONSET_DIR/icon_256x256.png" "$ICONSET_DIR/icon_128x128@2x.png"
sync_twin "$ICONSET_DIR/icon_512x512.png" "$ICONSET_DIR/icon_256x256@2x.png"

cat > "$TMP_DIR/CatalogContents.json" << 'JSONEOF'
{
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSONEOF

cat > "$TMP_DIR/AppIconContents.json" << 'JSONEOF'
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

write_xcassets() {
    local target_xcassets="$1"
    local appiconset="$target_xcassets/AppIcon.appiconset"
    local file
    mkdir -p "$appiconset"
    for file in "${ICON_FILES[@]}"; do
        cp -f "$ICONSET_DIR/$file" "$appiconset/$file"
    done
    cp -f "$TMP_DIR/CatalogContents.json" "$target_xcassets/Contents.json"
    cp -f "$TMP_DIR/AppIconContents.json" "$appiconset/Contents.json"
}

write_xcassets "$BUILD_XCASSETS"
write_xcassets "$CONFIG_XCASSETS"

mkdir -p "$PROJECT_DIR/Build/Mac/Resources/Graphics"
cp -f "$ICON_SRC" "$GENERATED_ICON"

echo "[SyncMacAppIcon] Updated macOS app icon catalogs"
