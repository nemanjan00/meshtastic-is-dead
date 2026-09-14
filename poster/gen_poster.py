#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Generate the BalCCon 2026 talk poster as a standalone A4 SVG.

Usage: python3 poster/gen_poster.py [out.svg]   (default: poster/poster.svg)
The QR box is a *placeholder* - paste a real, scan-tested QR in before printing.
"""
MONO = "'Hack','JetBrains Mono','Fira Code','DejaVu Sans Mono',ui-monospace,monospace"
BG="#282a36"; FG="#f8f8f2"; CY="#8be9fd"; GR="#50fa7b"; PU="#bd93f9"; PK="#ff79c6"; RD="#ff5555"; CM="#6272a4"

# Signal contact link encoded in the poster QR (foxhunt invite).
QR_URL = "https://signal.me/#eu/cZ6ZGqctDcHiQmcjxFf3Ti4EY14ywp5RX_Plw2XZj90CQNjkzq9Aba1dcFZYO80Z"

N = {
 1:(900,1480), 2:(1180,1372), 3:(1500,1520), 4:(1852,1398), 5:(2186,1548),
 6:(1020,1782), 7:(1360,1884), 8:(1700,1760), 9:(2050,1902), 10:(2252,1770),
 11:(1150,2178), 12:(1520,2286), 13:(1880,2158), 14:(2178,2318),
}
RED = {3, 9}
PINK = 12

EDGES = [(1,2),(2,3),(3,4),(4,5),(1,6),(2,6),(3,7),(4,8),(5,9),(6,7),(7,8),
         (8,9),(9,10),(5,10),(6,11),(7,11),(7,12),(8,13),(9,13),(11,12),
         (12,13),(13,14),(9,14),(3,8),(2,7),(10,14)]
BROKEN = {(2,3),(3,4),(3,8),(5,9),(9,13),(11,12),(12,13)}

o = []
a = o.append
a('<?xml version="1.0" encoding="UTF-8"?>')
a('<svg xmlns="http://www.w3.org/2000/svg" width="2480" height="3508" '
  'viewBox="0 0 2480 3508" font-family="%s">' % MONO)

a('  <title>MESHTASTIC IS DEAD / long live meshtastic - BalCCon 2026</title>')
a('  <rect x="0" y="0" width="2480" height="3508" fill="%s"/>' % BG)
# thin frame
a('  <rect x="120" y="120" width="2240" height="3268" fill="none" stroke="%s" stroke-width="2" opacity="0.35"/>' % CM)

# --- header line ---
a('  <text x="200" y="300" font-size="42" fill="%s" letter-spacing="4">'
  '<tspan fill="%s">$</tspan> ./hackmesh --break-all --observe</text>' % (CM, GR))

# --- title ---
a('  <!-- QR: placeholder only - drop a real generated QR here before printing -->')
a('  <text x="200" y="700" font-size="180" font-weight="bold" fill="%s" letter-spacing="8">MESHTASTIC IS DEAD</text>' % RD)
a('  <line x1="200" y1="762" x2="2280" y2="762" stroke="%s" stroke-width="3" opacity="0.5"/>' % CM)
a('  <text x="2280" y="900" text-anchor="end" font-size="112" fill="%s" letter-spacing="4">long live meshtastic</text>' % GR)

# --- subtitle ---
a('  <text x="200" y="1044" font-size="46" fill="%s" letter-spacing="2">Breaking a mesh network layer by layer</text>' % FG)
a('  <text x="200" y="1112" font-size="46" fill="%s" letter-spacing="2" xml:space="preserve">'
  '<tspan fill="%s">// </tspan>and why it survives anyway</text>' % (FG, CM))

# --- mesh config panel (top-right) ---
px, py, pw, ph = 1520, 966, 760, 356
a('  <rect x="%d" y="%d" width="%d" height="%d" fill="none" stroke="%s" stroke-width="2.5" opacity="0.9"/>'
  % (px, py, pw, ph, CM))
a('  <text x="%d" y="%d" font-size="30" fill="%s" letter-spacing="4">'
  '<tspan fill="%s"># </tspan>mesh.conf</text>' % (px+28, py+52, CY, CM))
a('  <line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="1.5" opacity="0.4"/>'
  % (px+28, py+72, px+pw-28, py+72, CM))
lx, vx = px+28, px+320
def row(y, label, value, vcol, tag=None, tagcol=None):
    a('  <text x="%d" y="%d" font-size="30" fill="%s">%s</text>' % (lx, y, CM, label))
    a('  <text x="%d" y="%d" font-size="30" fill="%s">%s</text>' % (vx, y, vcol, value))
    if tag:
        a('  <text x="%d" y="%d" font-size="26" fill="%s">%s</text>' % (px+pw-28, y, tagcol, tag))
        # right-align the tag
        o[-1] = o[-1].replace('font-size="26"', 'font-size="26" text-anchor="end"')
row(py+128, "preset",   "LongFast",       GR)
row(py+178, "channels", "",               FG)
row(py+224, "  BalCCon",        "AQ==", CY, "monitor",       CM)
row(py+270, "  BalCConWarzone", "AQ==", PK, "☠ fair game", RD)
a('  <text x="%d" y="%d" font-size="24" fill="%s" xml:space="preserve">'
  '<tspan fill="%s">// </tspan>key AQ== = default public PSK &#8212; no privacy</text>'
  % (lx, py+326, CM, RD))

# --- layer stack (left) ---
layers = [("PAYLOAD","broken",RD),("PORTNUM","broken",RD),("ENCRYPTION","broken",RD),
          ("ROUTING","broken",RD),("PHYSICAL","rock beats radio",GR)]
bx, bw, bh, gap = 200, 470, 132, 68
y0 = 1360
a('  <text x="200" y="1300" font-size="34" fill="%s" letter-spacing="6">LAYERS</text>' % CM)
for i,(name,tag,col) in enumerate(layers):
    y = y0 + i*(bh+gap)
    a('  <rect x="%d" y="%d" width="%d" height="%d" fill="none" stroke="%s" stroke-width="2.5" opacity="0.9"/>'
      % (bx, y, bw, bh, CY))
    a('  <text x="%d" y="%d" font-size="38" fill="%s" letter-spacing="3">%s</text>' % (bx+28, y+54, CY, name))
    mark = "✗" if col == RD else "✓"
    a('  <text x="%d" y="%d" font-size="30" fill="%s" letter-spacing="2">%s %s</text>'
      % (bx+28, y+102, col, mark, tag))
    if col == RD:
        a('  <line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="2" opacity="0.55"/>'
          % (bx+8, y+bh-14, bx+bw-8, y+16, RD))

# --- mesh ---
a('  <text x="820" y="1300" font-size="34" fill="%s" letter-spacing="6">MESH</text>' % CM)
a('  <g stroke-linecap="round">')
for (u,v) in EDGES:
    x1,y1 = N[u]; x2,y2 = N[v]
    if (u,v) in BROKEN:
        a('    <line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="2.5" '
          'stroke-dasharray="14 18" opacity="0.85"/>' % (x1,y1,x2,y2,RD))
    else:
        a('    <line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="2" opacity="0.75"/>'
          % (x1,y1,x2,y2,CM))
a('  </g>')

for k,(x,y) in N.items():
    if k in RED:
        a('  <circle cx="%d" cy="%d" r="46" fill="%s" opacity="0.10"/>' % (x,y,RD))
        a('  <circle cx="%d" cy="%d" r="32" fill="none" stroke="%s" stroke-width="2" opacity="0.45"/>' % (x,y,RD))
        a('  <circle cx="%d" cy="%d" r="19" fill="%s" stroke="%s" stroke-width="5"/>' % (x,y,BG,RD))
        a('  <circle cx="%d" cy="%d" r="7" fill="%s"/>' % (x,y,RD))
    elif k == PINK:
        a('  <circle cx="%d" cy="%d" r="46" fill="%s" opacity="0.10"/>' % (x,y,PK))
        a('  <circle cx="%d" cy="%d" r="21" fill="%s" stroke="%s" stroke-width="5"/>' % (x,y,BG,PK))
        a('  <text x="%d" y="%d" font-size="64" fill="%s" text-anchor="middle">☠</text>' % (x, y+100, PK))
    else:
        a('  <circle cx="%d" cy="%d" r="15" fill="%s" stroke="%s" stroke-width="3"/>' % (x,y,BG,CM))
        a('  <circle cx="%d" cy="%d" r="5" fill="%s"/>' % (x,y,CM))

# small annotations
a('  <text x="1500" y="1448" font-size="26" fill="%s" text-anchor="middle" letter-spacing="2">compromised</text>' % RD)
a('  <text x="2050" y="1830" font-size="26" fill="%s" text-anchor="middle" letter-spacing="2">compromised</text>' % RD)

# legend
ly = 2520
a('  <g font-size="28" letter-spacing="2">')
a('    <circle cx="838" cy="%d" r="10" fill="%s"/>' % (ly-9, CM))
a('    <text x="874" y="%d" fill="%s">node</text>' % (ly, CM))
a('    <circle cx="1108" cy="%d" r="10" fill="%s"/>' % (ly-9, RD))
a('    <text x="1144" y="%d" fill="%s">owned</text>' % (ly, RD))
a('    <line x1="1400" y1="%d" x2="1490" y2="%d" stroke="%s" stroke-width="2.5" stroke-dasharray="12 14"/>' % (ly-9, ly-9, RD))
a('    <text x="1512" y="%d" fill="%s">intercepted link</text>' % (ly, CM))
a('  </g>')

# --- bottom block ---
a('  <line x1="200" y1="2760" x2="2280" y2="2760" stroke="%s" stroke-width="3" opacity="0.5"/>' % CM)
a('  <text x="200" y="2880" font-size="52" fill="%s" letter-spacing="4">BalCCon 2026 '
  '<tspan fill="%s">&#183;</tspan> Tesla <tspan fill="%s">&#183;</tspan> Sep 20, 12:00&#8211;13:00</text>' % (CY, CM, CM))
a('  <text x="200" y="2966" font-size="60" fill="%s" letter-spacing="2">nemanjan00 '
  '<tspan fill="%s">&#8212;</tspan> Nemanja Nedeljković</text>' % (FG, PK))
a('  <text x="200" y="3042" font-size="60" fill="%s" letter-spacing="2">Gonzo '
  '<tspan fill="%s">&#8212;</tspan> Aleksandar Stojić</text>' % (FG, PK))
a('  <text x="200" y="3108" font-size="42" fill="%s" letter-spacing="3">@meshserbia</text>' % CM)
a('  <text x="200" y="3210" font-size="34" fill="%s" letter-spacing="3">'
  '<tspan fill="%s">$</tspan> git clone hackmesh</text>' % (CM, GR))

# --- QR: real, scan-tested Signal contact link (foxhunt invite) ---
# Rendered as dark modules on a light quiet-zone panel so every scanner
# reads it, even against the dark poster. Content = QR_URL (top of file).
qx, qy, qs = 1960, 2790, 320
try:
    import segno
    qr = segno.make(QR_URL, error='q')
    mat = qr.matrix
    n = len(mat)
    border = 4                      # standard quiet zone
    total = n + 2 * border
    m = qs / total                  # module size in user units
    # light panel (the quiet zone) + dark modules on top
    a('  <rect x="%.2f" y="%.2f" width="%d" height="%d" fill="%s"/>' % (qx, qy, qs, qs, FG))
    d = []
    for r, rowbits in enumerate(mat):
        for c, bit in enumerate(rowbits):
            if bit:
                x = qx + (c + border) * m
                y = qy + (r + border) * m
                d.append('M%.2f %.2fh%.2fv%.2fh%.2fz' % (x, y, m, m, -m))
    a('  <path d="%s" fill="%s" shape-rendering="crispEdges"/>' % (''.join(d), BG))
except Exception:
    # Fallback placeholder if segno is unavailable - do NOT print this.
    a('  <rect x="%d" y="%d" width="%d" height="%d" fill="none" stroke="%s" stroke-width="3"/>' % (qx,qy,qs,qs,CM))
    a('  <text x="%d" y="%d" font-size="30" fill="%s" text-anchor="middle" letter-spacing="4">QR</text>'
      % (qx+qs/2, qy+qs/2+22, CM))
a('  <text x="%d" y="%d" font-size="32" fill="%s" text-anchor="middle" letter-spacing="3">signal '
  '<tspan fill="%s">&#183;</tspan> foxhunt</text>' % (qx+qs/2, qy+qs+52, CY, CM))
a('  <text x="%d" y="%d" font-size="26" fill="%s" text-anchor="middle" letter-spacing="1">'
  'want to play? scan &amp; ping me</text>' % (qx+qs/2, qy+qs+92, CM))

a('</svg>')
import os, sys
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'poster.svg')
open(out, 'w', encoding='utf-8').write('\n'.join(o) + '\n')
print('wrote', out)
