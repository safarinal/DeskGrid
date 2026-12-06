import sys
out = sys.argv[1]
FONT = "'Segoe UI Variable Display','Segoe UI',-apple-system,BlinkMacSystemFont,'Helvetica Neue',Arial,sans-serif"
MONO = "'Cascadia Code','Fira Code',Consolas,'DejaVu Sans Mono',monospace"
PAL = ["#22d3ee","#38bdf8","#818cf8","#a78bfa","#f472b6","#fb923c","#fbbf24","#34d399"]

# ------------------------------------------------------------- banner
W, H = 1280, 360
s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" role="img" aria-labelledby="t d">',
 '<title id="t">DeskGrid</title><desc id="d">DeskGrid banner: a glassy 4x4 icon grid and the tagline "Feather-light 4x4 sliding desktop organizer for Windows 11".</desc>',
 '''<defs>
<linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#050a14"/><stop offset=".55" stop-color="#0b1a30"/><stop offset="1" stop-color="#0e3a5a"/></linearGradient>
<radialGradient id="glow1" cx=".82" cy=".35" r=".55"><stop offset="0" stop-color="#22d3ee" stop-opacity=".38"/><stop offset="1" stop-color="#22d3ee" stop-opacity="0"/></radialGradient>
<radialGradient id="glow2" cx=".1" cy=".95" r=".6"><stop offset="0" stop-color="#818cf8" stop-opacity=".28"/><stop offset="1" stop-color="#818cf8" stop-opacity="0"/></radialGradient>
<linearGradient id="glass" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#fff" stop-opacity=".20"/><stop offset="1" stop-color="#fff" stop-opacity=".04"/></linearGradient>
<linearGradient id="title" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#a5f3fc"/></linearGradient>
<linearGradient id="tile" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#67e8f9" stop-opacity=".95"/><stop offset="1" stop-color="#6366f1" stop-opacity=".85"/></linearGradient>
<filter id="blur"><feGaussianBlur stdDeviation="14"/></filter>
<clipPath id="r"><rect width="1280" height="360" rx="22"/></clipPath>
</defs>''',
 '<g clip-path="url(#r)">',
 f'<rect width="{W}" height="{H}" fill="url(#bg)"/><rect width="{W}" height="{H}" fill="url(#glow1)"/><rect width="{W}" height="{H}" fill="url(#glow2)"/>']
# faint background grid lines
for x in range(0, W, 40): s.append(f'<line x1="{x}" y1="0" x2="{x}" y2="{H}" stroke="#fff" stroke-opacity=".025"/>')
for y in range(0, H, 40): s.append(f'<line x1="0" y1="{y}" x2="{W}" y2="{y}" stroke="#fff" stroke-opacity=".025"/>')
# 4x4 glass panel
px, py, cell, gap = 830, 22, 54, 12
pw = 4*cell + 3*gap + 40
s.append(f'<rect x="{px}" y="{py}" width="{pw}" height="{pw}" rx="28" fill="#22d3ee" opacity=".18" filter="url(#blur)"/>')
s.append(f'<rect x="{px}" y="{py}" width="{pw}" height="{pw}" rx="28" fill="url(#glass)" stroke="#fff" stroke-opacity=".28"/>')
lit = {0,1,3,5,6,10,11,12,15}
i = 0
for r in range(4):
    for c in range(4):
        x = px + 20 + c*(cell+gap); y = py + 20 + r*(cell+gap)
        if i in lit:
            col = PAL[(i*3) % len(PAL)]
            s.append(f'<rect x="{x}" y="{y}" width="{cell}" height="{cell}" rx="16" fill="{col}" fill-opacity=".85"/>')
            s.append(f'<rect x="{x}" y="{y}" width="{cell}" height="{cell}" rx="16" fill="url(#glass)"/>')
            s.append(f'<rect x="{x+16}" y="{y+16}" width="{cell-32}" height="{cell-32}" rx="8" fill="#fff" fill-opacity=".35"/>')
        else:
            s.append(f'<rect x="{x}" y="{y}" width="{cell}" height="{cell}" rx="16" fill="#fff" fill-opacity=".06" stroke="#fff" stroke-opacity=".14"/>')
        i += 1
# floating 17th-slot hint
x = px + 20; y = py + 20 + 4*(cell+gap) + 8
s.append(f'<rect x="{x}" y="{y+2}" width="{cell}" height="{cell-24}" rx="12" fill="none" stroke="#22d3ee" stroke-width="2" stroke-dasharray="6 6" opacity=".85"/>')
s.append(f'<text x="{x+cell+16}" y="{y+22}" font-family="{MONO}" font-size="14" fill="#67e8f9" opacity=".9">+ row 5 · temporary</text>')
# text
s.append(f'<text x="64" y="150" font-family="{FONT}" font-size="86" font-weight="700" letter-spacing="-2" fill="url(#title)">DeskGrid</text>')
s.append(f'<text x="68" y="196" font-family="{FONT}" font-size="26" fill="#cbd5e1">Feather-light 4×4 sliding desktop organizer for Windows 11</text>')
s.append(f'<text x="68" y="232" font-family="{FONT}" font-size="20" fill="#7dd3fc">极致轻量的 Windows 11 原生 4×4 滑动桌面收纳</text>')
chips = ["C++20", "Win32", "Direct2D", "DirectComposition", "0% idle CPU"]
cx = 68
for ch in chips:
    w = 14*len(ch)*0.62 + 28
    s.append(f'<rect x="{cx}" y="268" width="{w:.0f}" height="34" rx="17" fill="#fff" fill-opacity=".08" stroke="#22d3ee" stroke-opacity=".55"/>')
    s.append(f'<text x="{cx+w/2:.0f}" y="290" text-anchor="middle" font-family="{MONO}" font-size="14" fill="#a5f3fc">{ch}</text>')
    cx += w + 12
s.append('</g><rect x=".5" y=".5" width="1279" height="359" rx="22" fill="none" stroke="#fff" stroke-opacity=".12"/></svg>')
open(f"{out}/banner.svg", "w", encoding="utf-8").write("\n".join(s))

# ------------------------------------------------------------- mockup
W, H = 1200, 700
m = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" role="img" aria-labelledby="t d">',
 '<title id="t">DeskGrid UI illustration</title><desc id="d">Hand-drawn illustration of DeskGrid: a 1x1 mosaic tile, an expanded 4x4 glass window with a dashed temporary fifth row, and a magnifying dock. Not a real screenshot.</desc>',
 '''<defs>
<linearGradient id="wall" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#0b1b3a"/><stop offset=".5" stop-color="#1e3a8a"/><stop offset="1" stop-color="#0e7490"/></linearGradient>
<radialGradient id="bloom" cx=".7" cy=".3" r=".6"><stop offset="0" stop-color="#67e8f9" stop-opacity=".35"/><stop offset="1" stop-color="#67e8f9" stop-opacity="0"/></radialGradient>
<linearGradient id="glass" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#fff" stop-opacity=".24"/><stop offset="1" stop-color="#fff" stop-opacity=".08"/></linearGradient>
<filter id="blur"><feGaussianBlur stdDeviation="18"/></filter>
<clipPath id="r"><rect width="1200" height="700" rx="18"/></clipPath>
</defs>''',
 '<g clip-path="url(#r)">',
 f'<rect width="{W}" height="{H}" fill="url(#wall)"/><rect width="{W}" height="{H}" fill="url(#bloom)"/>']
# desktop icon column (faux)
names = ["Notes","Photos","Projects","Music"]
for k, n in enumerate(names):
    y = 40 + k*96
    m.append(f'<rect x="40" y="{y}" width="48" height="48" rx="10" fill="{PAL[(k*2+1)%8]}" fill-opacity=".8"/>')
    m.append(f'<text x="64" y="{y+66}" text-anchor="middle" font-family="{FONT}" font-size="12" fill="#e2e8f0">{n}</text>')
# 1x1 folded tile
tx, ty = 150, 56
m.append(f'<rect x="{tx}" y="{ty}" width="78" height="82" rx="18" fill="url(#glass)" stroke="#fff" stroke-opacity=".35"/>')
for k in range(4):
    mx = tx + 11 + (k%2)*(26+6); my = ty + 12 + (k//2)*(26+6)
    m.append(f'<rect x="{mx}" y="{my}" width="26" height="26" rx="7" fill="{PAL[(k*2)%8]}" fill-opacity=".9"/>')
m.append(f'<text x="{tx+39}" y="{ty+104}" text-anchor="middle" font-family="{FONT}" font-size="12" fill="#e2e8f0">Folded 1×1</text>')
m.append(f'<text x="{tx+39}" y="{ty+120}" text-anchor="middle" font-family="{FONT}" font-size="11" fill="#93c5fd">hover → blooms to 4×4</text>')
# arrow
m.append(f'<path d="M245 100 C 290 100, 300 100, 335 100" stroke="#67e8f9" stroke-width="2.5" fill="none" stroke-dasharray="3 7" stroke-linecap="round"/><path d="M335 100 l-10 -7 m10 7 l-10 7" stroke="#67e8f9" stroke-width="2.5" fill="none" stroke-linecap="round"/>')
# 4x4 window
gx, gy, cell, gap = 360, 40, 78, 16
gw = 4*cell + 3*gap + 40
gh = 4*cell + 3*gap + 40 + 28
m.append(f'<rect x="{gx}" y="{gy}" width="{gw}" height="{gh}" rx="26" fill="#22d3ee" opacity=".16" filter="url(#blur)"/>')
m.append(f'<rect x="{gx}" y="{gy}" width="{gw}" height="{gh}" rx="26" fill="url(#glass)" stroke="#fff" stroke-opacity=".38"/>')
m.append(f'<text x="{gx+24}" y="{gy+28}" font-family="{FONT}" font-size="14" font-weight="600" fill="#f1f5f9">Workspace</text>')
m.append(f'<rect x="{gx+gw-12}" y="{gy+60}" width="3" height="120" rx="1.5" fill="#fff" fill-opacity=".55"/>')
labels = ["Docs","Photos","Terminal","Mail","Code","Maps","Music","Notes","Video","Chat","Files","Recycle","Control","Games","Web","Tools"]
i = 0
for r in range(4):
    for c in range(4):
        x = gx+20+c*(cell+gap); y = gy+44+r*(cell+gap+0)
        col = PAL[(i*3+r) % 8]
        m.append(f'<rect x="{x+13}" y="{y+4}" width="{cell-26}" height="{cell-26}" rx="14" fill="{col}" fill-opacity=".9"/>')
        m.append(f'<rect x="{x+13}" y="{y+4}" width="{cell-26}" height="{cell-26}" rx="14" fill="url(#glass)"/>')
        m.append(f'<text x="{x+cell/2}" y="{y+cell-8}" text-anchor="middle" font-family="{FONT}" font-size="12" fill="#f1f5f9">{labels[i]}</text>')
        i += 1
# dashed 17th row slot
x = gx+20; y = gy+44+4*(cell+gap)
m.append(f'<rect x="{x+13}" y="{y+4}" width="{cell-26}" height="{cell-26}" rx="14" fill="#22d3ee" fill-opacity=".10" stroke="#67e8f9" stroke-width="2" stroke-dasharray="6 6"/>')
m.append(f'<text x="{x+cell+30}" y="{y+34}" font-family="{MONO}" font-size="14" fill="#a5f3fc">item 17 → temporary 5th row</text>')
m.append(f'<text x="{x+cell+30}" y="{y+54}" font-family="{MONO}" font-size="12" fill="#93c5fd">springs back to 4×4 on drop</text>')
# annotations right
ax = gx + gw + 40
notes = [("Desktop-layer window", "above wallpaper, below apps; survives Win+D"),
         ("Physics scrolling", "rubber-band edges · exact damped spring"),
         ("Native context menu", "right-click → system IContextMenu"),
         ("Safe vault mode", "desktop items move in, one click to restore")]
for k, (a, b) in enumerate(notes):
    y = 90 + k*86
    m.append(f'<circle cx="{ax}" cy="{y}" r="5" fill="#22d3ee"/>')
    m.append(f'<text x="{ax+16}" y="{y+5}" font-family="{FONT}" font-size="17" font-weight="600" fill="#f1f5f9">{a}</text>')
    m.append(f'<text x="{ax+16}" y="{y+26}" font-family="{FONT}" font-size="13" fill="#bfdbfe">{b}</text>')
# dock
dy = 560
sizes = [46,46,52,64,72,64,52,46,46,46]
dw = sum(sizes) + 9*10 + 40
dx = (W - dw)/2
m.append(f'<rect x="{dx}" y="{dy}" width="{dw}" height="80" rx="26" fill="url(#glass)" stroke="#fff" stroke-opacity=".35"/>')
x = dx + 20
for k, sz in enumerate(sizes):
    if k == 7:
        m.append(f'<rect x="{x-5}" y="{dy+14}" width="1.5" height="52" fill="#fff" fill-opacity=".4"/>'); x += 6
    m.append(f'<rect x="{x}" y="{dy+68-sz}" width="{sz}" height="{sz}" rx="{sz*0.24:.0f}" fill="{PAL[(k*3)%8]}" fill-opacity=".92"/>')
    if k >= 7:
        m.append(f'<circle cx="{x+sz/2}" cy="{dy+74}" r="2.5" fill="#e2e8f0"/>')
    x += sz + 10
m.append(f'<text x="{W/2}" y="{dy-12}" text-anchor="middle" font-family="{FONT}" font-size="13" fill="#bfdbfe">Dock: cosine-kernel magnification · pinned | running apps</text>')
# watermark
m.append(f'<rect x="0" y="{H-44}" width="{W}" height="44" fill="#020617" fill-opacity=".72"/>')
m.append(f'<text x="{W/2}" y="{H-17}" text-anchor="middle" font-family="{MONO}" font-size="14" fill="#fcd34d">ILLUSTRATION ONLY — hand-drawn mock-up, not a real screenshot. Real screenshots coming soon.</text>')
m.append('</g></svg>')
open(f"{out}/mockup.svg", "w", encoding="utf-8").write("\n".join(m))
