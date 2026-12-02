#!/bin/sh
set -eu

APP_PATH="${1:-build/companion/DenPod.app}"
DMG_PATH="${2:-build/companion/DenPod.dmg}"
VOLNAME="DenPod"

if [ ! -d "$APP_PATH" ]; then
    echo "make_dmg.sh: missing app bundle at $APP_PATH" >&2
    exit 1
fi

STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/denpod-dmg.XXXXXX")"
trap 'rm -rf "$STAGE_DIR"' EXIT

cp -R "$APP_PATH" "$STAGE_DIR/DenPod.app"
ln -s /Applications "$STAGE_DIR/Applications"

rm -f "$DMG_PATH"
mkdir -p "$(dirname "$DMG_PATH")"
hdiutil create -volname "$VOLNAME" -srcfolder "$STAGE_DIR" -ov -format UDZO "$DMG_PATH" >/dev/null
hdiutil verify "$DMG_PATH" >/dev/null

SHA256="$(shasum -a 256 "$DMG_PATH" | awk '{print $1}')"
echo "companion-dmg: $DMG_PATH (sha256: $SHA256)"
