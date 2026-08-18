#!/usr/bin/env bash
# Regenerate src/hm_font.c — one LVGL font that renders everything the UI needs:
#   * Montserrat-Medium: ASCII + degree + bullet
#   * FontAwesome (LVGL's exact symbol list): LV_SYMBOL_* (wifi/battery/warning…)
#   * DejaVuSans: the ◀ ▶ … glyphs Montserrat lacks
#   * Noto Emoji (monochrome): a curated common-emoji subset for decoded text
#
# Deps: node/npx (pulls lv_font_conv), and the LVGL built-in TTFs from the
# compiled lvgl libdep. Noto Emoji is fetched once into this dir.
set -euo pipefail
cd "$(dirname "$0")"

LVGL_FONTS="../../.pio/libdeps/tlora-pager/lvgl/scripts/built_in_font"
OUT="../../src/hm_font.c"

[ -f NotoEmoji.ttf ] || curl -fsSL \
  "https://raw.githubusercontent.com/google/fonts/main/ofl/notoemoji/NotoEmoji%5Bwght%5D.ttf" \
  -o NotoEmoji.ttf

# LVGL's built-in FontAwesome symbol codepoints (from built_in_font_gen.py).
SYMS="61441,61448,61451,61452,61453,61457,61459,61461,61465,61468,61473,61478,61479,61480,61502,61507,61512,61515,61516,61517,61521,61522,61523,61524,61543,61544,61550,61552,61553,61556,61559,61560,61561,61563,61587,61589,61636,61637,61639,61641,61664,61671,61674,61683,61724,61732,61787,61931,62016,62017,62018,62019,62020,62087,62099,62212,62189,62810,63426,63650"

# Curated common emoji (faces/gestures/hearts/symbols + mesh-y satellite/globe).
EMOJI="0x1F600-0x1F64F,0x1F440-0x1F450,0x1F525,0x1F680,0x1F389,0x1F38A,0x1F3B5,0x1F4A9,0x1F4AF,0x1F4A5,0x1F4AA,0x1F30D,0x1F4E1,0x1F50B,0x2764,0x2B50,0x2705,0x274C,0x2728,0x26A1,0x2757,0x2753"

npx --yes lv_font_conv@1.5.3 \
  --bpp 4 --size 16 --format lvgl --no-compress --no-prefilter \
  --force-fast-kern-format --lv-font-name hm_font -o "$OUT" \
  --font "$LVGL_FONTS/Montserrat-Medium.ttf" -r '0x20-0x7F,0xB0,0x2022' \
  --font "$LVGL_FONTS/FontAwesome5-Solid+Brands+Regular.woff" -r "$SYMS" \
  --font "$LVGL_FONTS/DejaVuSans.ttf" -r '0x25C0,0x25B6,0x2026' \
  --font NotoEmoji.ttf -r "$EMOJI"

echo "wrote $OUT"
