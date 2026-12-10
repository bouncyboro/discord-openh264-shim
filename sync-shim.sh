#!/bin/sh
set -eu
SHIM="$HOME/.local/share/discord-openh264-shim/libopenh264-shim.so"
TARGET="$HOME/.config/discord/discord_asset_cache/openh264/libopenh264-2.7.0-linux64.8.so"

sleep 2
[ -f "$TARGET" ] || exit 0
cmp -s "$SHIM" "$TARGET" && exit 0

cp -f "$SHIM" "$TARGET.tmp"
mv -f "$TARGET.tmp" "$TARGET"
