#!/bin/sh
# Render poster/poster.svg to PDF (+ a preview PNG).
#
# Inkscape is preferred because it can convert every glyph to a path, so the
# print shop gets geometry instead of a font reference it may not have.
# librsvg (rsvg-convert) is the fallback: cairo embeds a subset of the fonts
# it actually found, so make sure poster/fonts.sh ran first.
set -eu
cd "$(dirname "$0")"
SVG=poster.svg
PDF=poster.pdf
PNG=poster-preview.png

if command -v inkscape >/dev/null 2>&1; then
  echo "renderer: inkscape (text converted to paths)"
  inkscape "$SVG" --export-text-to-path --export-type=svg \
           --export-filename=poster-outlined.svg >/dev/null
  inkscape poster-outlined.svg --export-type=pdf --export-filename="$PDF" >/dev/null
  inkscape poster-outlined.svg --export-type=png --export-width=1240 \
           --export-filename="$PNG" >/dev/null
elif command -v rsvg-convert >/dev/null 2>&1; then
  echo "renderer: rsvg-convert (fonts embedded, NOT outlined)"
  rsvg-convert -f pdf -o "$PDF" "$SVG"
  rsvg-convert -w 1240 -o "$PNG" "$SVG"
else
  echo "need inkscape or rsvg-convert" >&2
  exit 1
fi
ls -l "$PDF" "$PNG"
