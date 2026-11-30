#!/usr/bin/env python3
"""
terraPen A2X commissioning plot generator.

Produces:
  - commissioning_full.gcode   one file, with $H homes and M0 pen-change pauses
  - stage_N_<pen>.gcode        the same job split per stage (for senders that ignore M0)
  - commissioning_plot.svg     layered SVG (one layer per pen) for preview / archive
  - commissioning_plan.json    the stages, pens and where each starts in the
                               full file, for terraDial to guide the run

Put commissioning_full.gcode and commissioning_plan.json in a folder called
"commissioning" on the plotter's SD card; terraDial runs it from
Settings > Machine > Commissioning. The full file carries
(MSG,TPSTAGE:i:N:event) before each event and (MSG,TPPEN:n:NAME:#rrggbb)
before each pen-change M0, which the dial reads to follow the run.

Coordinates: mm, origin bottom-left, Y up (terraForge default for the A2X).
Every "event" (a home or a pen change) writes one row in each of the four corner
vernier stations, one ring on each station bullseye, one diameter through the
centre rosette and one line in the log table, all in the pen that is loaded.
"""
import json, math, os, sys
from HersheyFonts import HersheyFonts

# ------------------------------------------------------------------ settings
PAGE_W, PAGE_H = 594.0, 420.0
PEN_UP, PEN_DOWN = "G0Z5", "G0Z0"
DRAW_F = 6000          # mm/min, match production drawSpeed
PARK = (297.0, 20.0)   # where the head waits for a pen change
PENS = [("black", "#111111"), ("red", "#d22b2b"), ("blue", "#1f5fd6")]

# Event sequence. kind: H = home, C = pen change (no home)
EVENTS = [
    ("H1", "H", 0),   # home, black   (reference row, should read 0/0)
    ("H2", "H", 0),   # home again after black geometry
    ("C2", "C", 1),   # pen change to red, no home
    ("H3", "H", 1),   # home with red loaded
    ("C3", "C", 2),   # pen change to blue, no home
    ("H4", "H", 2),   # final home
]
N_EV = len(EVENTS)

OUT = sys.argv[1] if len(sys.argv) > 1 else "out"
os.makedirs(OUT, exist_ok=True)

# ------------------------------------------------------------------ text
_font = HersheyFonts(); _font.load_default_font("futural")
_cap = 21.0  # futural cap height in font units (measured below)
def _measure():
    global _cap
    ys = [p[1] for seg in _font.lines_for_text("H") for p in seg]
    _cap = max(ys) - min(ys)
_measure()

def text(s, x, y, h, ang=0.0, anchor="start"):
    """Single-stroke text, baseline-left at (x,y), cap height h mm. Returns polylines."""
    segs = list(_font.lines_for_text(s))
    if not segs: return []
    ys0 = max(p[1] for seg in _font.lines_for_text("H") for p in seg)  # font Y runs down
    k = h / _cap
    xs = [p[0] for seg in segs for p in seg]
    w = (max(xs) - min(xs)) * k; x0 = min(xs)
    off = {"start": 0, "middle": -w / 2, "end": -w}[anchor]
    c, s_ = math.cos(math.radians(ang)), math.sin(math.radians(ang))
    def tf(p):
        lx = (p[0] - x0) * k + off
        ly = (ys0 - p[1]) * k
        return (x + lx * c - ly * s_, y + lx * s_ + ly * c)
    polys = []
    for a, b in segs:
        a, b = tf(a), tf(b)
        if polys and math.dist(polys[-1][-1], a) < 1e-6:
            polys[-1].append(b)
        else:
            polys.append([a, b])
    return polys

# ------------------------------------------------------------------ primitives
def line(a, b): return [[a, b]]
def arc(cx, cy, r, a0, a1, step_mm=0.5):
    n = max(8, int(abs(math.radians(a1 - a0)) * r / step_mm))
    return [[(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
              cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]]
def circle(cx, cy, r, start=0.0, ccw=True):
    return arc(cx, cy, r, start, start + (360 if ccw else -360))
def rect(x0, y0, x1, y1):
    return [[(x0, y0), (x1, y0), (x1, y1), (x0, y1), (x0, y0)]]

# per-stage drawing buckets: stage index == event index; each holds (pen, polylines)
stages = [[] for _ in range(N_EV)]
def add(ev, polys): stages[ev].extend(polys)

# ------------------------------------------------------------------ corner stations
ST = 56.0
STATIONS = {  # label: bottom-left of block
    "A": (6.0, PAGE_H - 6 - ST),            # top-left
    "B": (PAGE_W - 6 - ST, PAGE_H - 6 - ST),# top-right
    "C": (PAGE_W - 6 - ST, 6.0),            # bottom-right
    "D": (6.0, 6.0),                        # bottom-left
}
ROW = 3.5
def station(ev, ox, oy, label):
    # layout (local): bullseye datum (10,14); Y-vernier columns x 22..43, centre y 14;
    # X-vernier rows y 33..54, centre x 34, row labels at x 12..20.
    dx, dy = ox + 10, oy + 14
    xcx = ox + 34; xtop = oy + 54.5
    ycy = oy + 14; yleft = ox + 22
    if ev == 0:
        # crosshair + station letter
        add(0, line((dx - 7, dy), (dx + 7, dy)) + line((dx, dy - 7), (dx, dy + 7)))
        add(0, text(label, ox + 2, oy + 44, 6))
        # X main scale: vertical lines 1.0 mm pitch spanning all rows
        for i in range(-12, 13):
            ext = 1.5 if i % 5 == 0 else 0.4
            add(0, line((xcx + i, xtop - N_EV * ROW - ext + 0.5), (xcx + i, xtop + ext)))
        for v, s in ((-9, "-1"), (0, "0"), (9, "+1")):
            add(0, text(s, xcx + v, xtop - N_EV * ROW - 3.8, 1.8, anchor="middle"))
        # Y main scale: horizontal lines 1.0 mm pitch spanning all columns
        for i in range(-12, 13):
            ext = 1.5 if i % 5 == 0 else 0.4
            add(0, line((yleft - ext, ycy + i), (yleft + N_EV * ROW - 0.5 + ext, ycy + i)))
    # bullseye ring for this event
    add(ev, circle(dx, dy, 1.0 + 0.8 * ev, start=90 * ev))
    # X vernier row: ticks at 0.9 mm pitch, reads X offset in 0.1 mm
    ry1 = xtop - ev * ROW; ry0 = ry1 - 2.6
    for j in range(-10, 11):
        top = ry1 if j % 5 == 0 else ry1 - 0.8
        add(ev, line((xcx + 0.9 * j, ry0), (xcx + 0.9 * j, top)))
    add(ev, text(EVENTS[ev][0], ox + 13, ry0 + 0.3, 2.0))
    # Y vernier column
    cx0 = yleft + ev * ROW; cx1 = cx0 + 2.6
    for j in range(-10, 11):
        rgt = cx1 if j % 5 == 0 else cx1 - 0.8
        add(ev, line((cx0, ycy + 0.9 * j), (rgt, ycy + 0.9 * j)))
    add(ev, text(EVENTS[ev][0], cx0 + 0.4, ycy + 11.5, 1.6, ang=90))

for ev in range(N_EV):
    for lab, (ox, oy) in STATIONS.items():
        station(ev, ox, oy, lab)

# ------------------------------------------------------------------ geometry field
CX, CY, R = 222.0, 210.0, 145.0
pen_first_event = {}
for i, (_, _, p) in enumerate(EVENTS):
    pen_first_event.setdefault(p, i)
GE = [pen_first_event[p] for p in range(3)]   # stage that carries each pen's geometry

# 1) concentric rings in thirds, joins spiral round, direction alternates per ring
rings = [12, 24, 36, 48, 60, 71.08, R]
for k, r in enumerate(rings):
    base = 17.0 * k
    for p in range(3):
        a0, a1 = base + 120 * p, base + 120 * (p + 1)
        if k % 2: a0, a1 = a1, a0
        add(GE[p], arc(CX, CY, r, a0, a1))

# 2) nine circles, each kissing its neighbours and the outer ring; colours alternate
n = 9; s = math.sin(math.pi / n)
Rc = R / (1 + s); rc = Rc * s
for i in range(n):
    th = 90 + 360 * i / n
    cx, cy = CX + Rc * math.cos(math.radians(th)), CY + Rc * math.sin(math.radians(th))
    # start/stop on the kiss point with the next circle (where two pens meet)
    start = th + 90 + 180 / n
    add(GE[i % 3], circle(cx, cy, rc, start=start, ccw=(i % 2 == 0)))

# 3) homing rosette: each event draws one diameter through the centre
for ev in range(N_EV):
    a = math.radians(30 * ev)
    add(ev, line((CX - R * math.cos(a), CY - R * math.sin(a)),
                 (CX + R * math.cos(a), CY + R * math.sin(a))))
    # tiny event tag just outside the outer ring
    tx, ty = CX + (R + 4) * math.cos(a), CY + (R + 4) * math.sin(a)
    add(ev, text(EVENTS[ev][0], tx, ty - 1, 2.0, anchor="middle"))

# 4) relay square: 10 mm dashes butted end to end, cycling pens
S = 150.0
corners = [(CX - S, CY - S), (CX + S, CY - S), (CX + S, CY + S), (CX - S, CY + S), (CX - S, CY - S)]
def along(t):
    side = int(t // (2 * S)); u = t - side * 2 * S
    (x0, y0), (x1, y1) = corners[side], corners[side + 1]
    f = u / (2 * S); return (x0 + (x1 - x0) * f, y0 + (y1 - y0) * f)
D = 10.0
for d in range(int(8 * S / D)):
    a, b = along(d * D), along((d + 1) * D - 1e-9)
    add(GE[d % 3], line(a, b))

# ------------------------------------------------------------------ right panel
PX = 392.0
add(0, text("terraPen", PX, 330, 14))
add(0, text("A2X COMMISSIONING PLOT", PX, 312, 4.2))
add(0, text("HOMING REPEATABILITY  /  PEN REGISTRATION  /  GEOMETRY", PX, 304, 2.2))

# log table
cols = [("EVENT", 18), ("PEN", 18)] + [(f"{s} {a}", 19) for s in "ABCD" for a in "XY"]
TW = sum(w for _, w in cols); RH = 8.0
ty1 = 292.0; ty0 = ty1 - RH * (N_EV + 1)
add(0, rect(PX, ty0, PX + TW, ty1))
x = PX
for name, w in cols:
    add(0, text(name, x + w / 2, ty1 - RH + 2.6, 2.4, anchor="middle"))
    x += w
    if x < PX + TW - 0.1: add(0, line((x, ty0), (x, ty1)))
for r in range(1, N_EV + 1):
    add(0, line((PX, ty1 - RH * r), (PX + TW, ty1 - RH * r)))
for ev, (name, kind, p) in enumerate(EVENTS):
    yb = ty1 - RH * (ev + 2) + 2.4
    add(ev, text(name, PX + 9, yb, 3.0, anchor="middle"))
    add(ev, text(PENS[p][0].upper(), PX + 27, yb, 2.4, anchor="middle"))

# reading notes
notes = [
    "READING A STATION: FIND THE SHORT TICK THAT LINES UP WITH A LONG LINE.",
    "EACH TICK = 0.1 MM, CENTRE = 0, RIGHT / UP = +.  RANGE +/- 1.0 MM.",
    "H1 IS THE REFERENCE ROW AND SHOULD READ 0.  H = AFTER HOMING ($H),",
    "C = AFTER A PEN CHANGE.  BULLSEYE RINGS SHOW ANY LARGER ERROR.",
    "CENTRE ROSETTE: ALL SIX DIAMETERS SHOULD MEET IN ONE POINT.",
    "RINGS, KISSING CIRCLES AND THE DASHED SQUARE ARE SHARED BETWEEN PENS:",
    "LOOK FOR STEPS, GAPS OR OVERLAPS WHERE ONE COLOUR HANDS OVER TO THE NEXT.",
]
for i, s in enumerate(notes):
    add(0, text(s, PX, ty0 - 9 - i * 5.0, 2.2))

# sign-off fields
fy = ty0 - 9 - len(notes) * 5.0 - 10
for i, lab in enumerate(["SERIAL", "DATE", "FIRMWARE", "PENS", "SIGNED"]):
    y = fy - i * 11
    add(0, text(lab, PX, y, 2.6))
    add(0, line((PX + 24, y - 0.5), (PX + 120, y - 0.5)))
add(2 if N_EV > 2 else 0, text("terrapen.xyz", PX, 72, 3.0))

# page frame corner marks (black)
for (x, y, sx, sy) in [(2, 2, 1, 1), (PAGE_W - 2, 2, -1, 1), (PAGE_W - 2, PAGE_H - 2, -1, -1), (2, PAGE_H - 2, 1, -1)]:
    add(0, [[(x + sx * 10, y), (x, y), (x, y + sy * 10)]])

# ------------------------------------------------------------------ ordering
def order(polys):
    """Greedy nearest-neighbour, allowing reversal of open paths."""
    rest = [p for p in polys if len(p) > 1]; out = []; cur = (0.0, 0.0)
    while rest:
        best, bi, rev = 1e18, 0, False
        for i, p in enumerate(rest):
            d0 = math.dist(cur, p[0])
            if d0 < best: best, bi, rev = d0, i, False
            closed = math.dist(p[0], p[-1]) < 1e-6
            if not closed:
                d1 = math.dist(cur, p[-1])
                if d1 < best: best, bi, rev = d1, i, True
        p = rest.pop(bi); p = p[::-1] if rev else p
        out.append(p); cur = p[-1]
    return out

# Station/rosette/log marks for an event go FIRST in that stage (right after the
# home or pen change), then that pen's geometry, so the reading reflects the event.
def stage_paths(ev):
    return order(stages[ev])

# ------------------------------------------------------------------ G-code
def g(v): return f"{v:.3f}".rstrip("0").rstrip(".")
# Machine-readable tags for terraDial, which runs this job and guides the
# operator through it (docs/commissioning-plot-handover.md in terraDial).
# No spaces, so nothing in the G-code parser's whitespace handling can
# split them. FluidNC echoes (MSG,...) comments as [MSG:...] lines.
def stage_tag(ev):
    return f"(MSG,TPSTAGE:{ev+1}:{N_EV}:{EVENTS[ev][0]})"

def pen_tag(p):
    name, colour = PENS[p]
    return f"(MSG,TPPEN:{p+1}:{name.upper()}:{colour})"

def gcode_stage(ev, polys, standalone):
    name, kind, p = EVENTS[ev]
    L = [f"; ---- stage {ev+1}/{N_EV}: event {name} ({'home' if kind=='H' else 'pen change'}), pen {PENS[p][0]}"]
    if standalone:
        L += ["G21", "G90", PEN_UP]
    else:
        L.append(stage_tag(ev))  # before the $H or the M0
    if kind == "C" and not standalone:
        L += [PEN_UP, f"G0 X{g(PARK[0])} Y{g(PARK[1])}", pen_tag(p), "M0"]
    if kind == "C" and standalone:
        L += [f"; load {PENS[p][0]} pen before running this file"]
    if kind == "H":
        L += [PEN_UP, "$H", "G90"]
    down = False
    for poly in polys:
        L.append(f"G0 X{g(poly[0][0])} Y{g(poly[0][1])}")
        L.append(PEN_DOWN)
        for x, y in poly[1:]:
            L.append(f"G1 X{g(x)} Y{g(y)} F{DRAW_F}")
        L.append(PEN_UP)
    return L

def travel_stats(polys):
    draw = sum(math.dist(a, b) for p in polys for a, b in zip(p, p[1:]))
    return draw, len(polys)

all_lines = [
    "; terraPen A2X commissioning plot",
    "; A2 landscape, origin bottom-left, mm. Uses G54 work offset as set on the machine.",
    "; $H between stages re-homes the machine; the corner verniers record the result.",
    "; M0 pauses for pen changes: load the pen, then press resume / cycle start.",
    "G21", "G90", PEN_UP,
]
# Where each stage starts in the full file, in lines and bytes. Bytes are
# what FluidNC's SD:<pct> status field counts, so terraDial can place a
# stage from the percentage alone if the MSG tags never reach it.
stage_start = []  # (line index, byte offset)
nbytes = lambda lines: sum(len(s.encode()) + 1 for s in lines)  # +1: "\n"
total_draw = 0
for ev in range(N_EV):
    polys = stage_paths(ev)
    d, n_ = travel_stats(polys); total_draw += d
    stage_start.append((len(all_lines), nbytes(all_lines)))
    all_lines += gcode_stage(ev, polys, standalone=False)
    # newline="\n": on Windows text mode would write CRLF, and the byte
    # offsets in the plan would drift from the file on the SD card.
    with open(os.path.join(OUT, f"stage_{ev+1}_{EVENTS[ev][0]}_{PENS[EVENTS[ev][2]][0]}.gcode"), "w", newline="\n") as f:
        f.write("\n".join(gcode_stage(ev, polys, standalone=True) + [PEN_UP, f"G0 X{g(PARK[0])} Y{g(PARK[1])}"]) + "\n")
all_lines += [PEN_UP, f"G0 X{g(PARK[0])} Y{g(PARK[1])}", "M2"]
with open(os.path.join(OUT, "commissioning_full.gcode"), "w", newline="\n") as f:
    f.write("\n".join(all_lines) + "\n")

# ------------------------------------------------------------------ plan
# The sidecar terraDial reads (commissioning/commissioning_plan.json on the
# SD card, next to the G-code). Compact keys: the dial parses it with a
# small fixed buffer.
total_lines, total_bytes = len(all_lines), nbytes(all_lines)
bounds = stage_start + [(total_lines, total_bytes)]
plan = {
    "version": 1,
    "file": "commissioning_full.gcode",
    "totalLines": total_lines,
    "totalBytes": total_bytes,
    "events": [
        {
            "name": name,
            "kind": "home" if kind == "H" else "pen",
            "pen": PENS[p][0].upper(),
            "colour": PENS[p][1],
            "startLine": bounds[ev][0],
            "lines": bounds[ev + 1][0] - bounds[ev][0],
            "startByte": bounds[ev][1],
            "bytes": bounds[ev + 1][1] - bounds[ev][1],
        }
        for ev, (name, kind, p) in enumerate(EVENTS)
    ],
}
with open(os.path.join(OUT, "commissioning_plan.json"), "w", newline="\n") as f:
    json.dump(plan, f, indent=1)
    f.write("\n")

# ------------------------------------------------------------------ SVG
def svg():
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" xmlns:inkscape="http://www.inkscape.org/namespaces/inkscape" '
           f'width="{PAGE_W}mm" height="{PAGE_H}mm" viewBox="0 0 {PAGE_W} {PAGE_H}">',
           f'<rect width="{PAGE_W}" height="{PAGE_H}" fill="#fbfaf6"/>']
    for p, (pname, col) in enumerate(PENS):
        out.append(f'<g inkscape:groupmode="layer" inkscape:label="{p+1}-{pname}" fill="none" stroke="{col}" '
                   f'stroke-width="0.3" stroke-linecap="round" stroke-linejoin="round">')
        for ev in range(N_EV):
            if EVENTS[ev][2] != p: continue
            for poly in stages[ev]:
                pts = " ".join(f"{x:.3f},{PAGE_H - y:.3f}" for x, y in poly)
                out.append(f'<polyline points="{pts}"/>')
        out.append("</g>")
    out.append("</svg>")
    return "\n".join(out)
with open(os.path.join(OUT, "commissioning_plot.svg"), "w") as f:
    f.write(svg())

print(f"stages: {N_EV}, draw length {total_draw/1000:.1f} m, est draw time {total_draw/DRAW_F:.1f} min @F{DRAW_F}")
