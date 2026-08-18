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

# Main emoji blocks (whatever Noto Emoji actually has in these is included;
# missing codepoints are silently skipped). Covers faces, pictographs (🌌 etc),
# transport, supplemental, misc symbols + dingbats, and the stars/hearts block.
EMOJI="0x2600-0x27BF,0x2B00-0x2BFF,0x1F300-0x1F5FF,0x1F600-0x1F64F,0x1F680-0x1F6FF,0x1F900-0x1F9FF,0x1FA70-0x1FAFF"

npx --yes lv_font_conv@1.5.3 \
  --bpp 4 --size 16 --format lvgl --no-compress --no-prefilter \
  --force-fast-kern-format --lv-font-name hm_font -o "$OUT" \
  --font "$LVGL_FONTS/Montserrat-Medium.ttf" -r '0x20-0x7F,0xB0,0x2022,0x0106,0x0107,0x010C,0x010D,0x0110,0x0111,0x0160,0x0161,0x017D,0x017E' \
  --font "$LVGL_FONTS/FontAwesome5-Solid+Brands+Regular.woff" -r "$SYMS" \
  --font NotoEmoji.ttf -r "$EMOJI"

echo "wrote $OUT"
