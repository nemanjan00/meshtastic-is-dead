#!/bin/sh
# Fetch the fonts the poster references into $FONTDIR (default: ~/.local/share/fonts)
# and refresh the fontconfig cache. Renderers silently fall back otherwise, which
# is exactly the failure mode we want to avoid for print.
set -eu
FONTDIR="${FONTDIR:-$HOME/.local/share/fonts}"
mkdir -p "$FONTDIR"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

fetch() { curl -fsSL -o "$2" "$1"; }

if [ ! -f "$FONTDIR/FiraCode-Regular.ttf" ]; then
  fetch https://github.com/tonsky/FiraCode/releases/download/6.2/Fira_Code_v6.2.zip "$tmp/fira.zip"
  unzip -qo "$tmp/fira.zip" 'ttf/*' -d "$tmp/fira"
  cp "$tmp"/fira/ttf/FiraCode-Regular.ttf "$tmp"/fira/ttf/FiraCode-Bold.ttf "$FONTDIR/"
fi

if [ ! -f "$FONTDIR/Hack-Regular.ttf" ]; then
  fetch https://github.com/source-foundry/Hack/releases/download/v3.003/Hack-v3.003-ttf.zip "$tmp/hack.zip"
  unzip -qo "$tmp/hack.zip" -d "$tmp/hack"
  find "$tmp/hack" -name '*.ttf' -exec cp {} "$FONTDIR/" \;
fi

# DejaVu carries the symbol glyphs the coding fonts lack (U+2717 cross, U+2620 skull).
if [ ! -f "$FONTDIR/DejaVuSans.ttf" ]; then
  fetch https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2 "$tmp/dejavu.tar.bz2"
  tar xf "$tmp/dejavu.tar.bz2" -C "$tmp"
  cp "$tmp"/dejavu-fonts-ttf-2.37/ttf/DejaVuSansMono*.ttf "$tmp"/dejavu-fonts-ttf-2.37/ttf/DejaVuSans.ttf "$FONTDIR/"
fi

fc-cache -f >/dev/null
echo "fonts ready in $FONTDIR"
