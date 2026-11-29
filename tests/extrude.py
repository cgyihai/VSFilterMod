# Regression tests for \extrude(depth[,angle]) 3D extrusion (patch m019).
#
# The extrusion paints shadow-colour copies of the word at 1px steps along
# the extrusion direction, forming the solid side of a 3D effect. Copies
# render even with zero shadow depth. These tests probe rendered ink geometry.

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render_frames  # noqa: E402

BS = chr(92)

if len(sys.argv) != 3:
    print("usage: extrude.py <vsfmrender> <workdir>")
    sys.exit(2)
RENDERER, WORK = sys.argv[1:]
FONTDIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "consistency", "fonts")

TEXT = "EXTRUDE"
POS = BS + "pos(320,180)" + BS + "an5" + BS + "bord0" + BS + "shad0"


def bbox(frame):
    xs = [p[0] for p in frame["nonzero"]]
    ys = [p[1] for p in frame["nonzero"]]
    return min(xs), min(ys), max(xs), max(ys)


def render(name, body):
    frames = render_frames(RENDERER, FONTDIR, WORK, name, body)
    assert frames, name + ": no frames"
    return frames[0]


def run():
    flat = render("ex-flat", "{" + POS + "}" + TEXT)
    ext = render("ex-basic", "{" + POS + BS + "extrude(20,45)}" + TEXT)

    fx0, fy0, fx1, fy1 = bbox(flat)
    ex0, ey0, ex1, ey1 = bbox(ext)

    # 1. extrusion extends ink down-right beyond the flat bbox (angle 45, y down)
    assert ex1 > fx1 + 8, "extrude right %d should exceed flat right %d" % (ex1, fx1)
    assert ey1 > fy1 + 8, "extrude bottom %d should exceed flat bottom %d" % (ey1, fy1)

    # 2. top-left origin unchanged (extrusion grows away from body)
    assert abs(ex0 - fx0) <= 2 and abs(ey0 - fy0) <= 2, "extrude origin should stay near flat"

    # 3. depth scaling: depth 40 reaches further than depth 20
    deep = render("ex-deep", "{" + POS + BS + "extrude(40,45)}" + TEXT)
    dx0, dy0, dx1, dy1 = bbox(deep)
    assert dx1 > ex1 + 8 and dy1 > ey1 + 8, "depth 40 should extend past depth 20"

    # 4. direction: angle 90 (straight down) barely extends right but far down;
    #    angle 0 (straight right) the opposite
    down = render("ex-down", "{" + POS + BS + "extrude(20,90)}" + TEXT)
    right = render("ex-right", "{" + POS + BS + "extrude(20,0)}" + TEXT)
    dwx0, dwy0, dwx1, dwy1 = bbox(down)
    rx0, ry0, rx1, ry1 = bbox(right)
    assert (dwy1 - fy1) > (dwx1 - fx1) + 8, "angle 90 should extend mostly downward"
    assert (rx1 - fx1) > (ry1 - fy1) + 8, "angle 0 should extend mostly rightward"

    # 5. \extrude0 disables
    off = render("ex-off", "{" + POS + BS + "extrude(20,45)" + BS + "extrude0}" + TEXT)
    ox0, oy0, ox1, oy1 = bbox(off)
    assert abs(ox1 - fx1) <= 1 and abs(oy1 - fy1) <= 1, "extrude0 should match flat"

    # 6. works without shadow depth (the POS block sets \shad0): ink exists far
    #    from the body only because of extrusion copies
    assert len(ext["nonzero"]) > len(flat["nonzero"]) * 1.5, "extrude should add ink mass"

    # 7. determinism
    again = render("ex-basic2", "{" + POS + BS + "extrude(20,45)}" + TEXT)
    assert len(again["nonzero"]) == len(ext["nonzero"]), "determinism"

    # 8. custom colour: extrusion pixels carry the override hue. angle 90,
    # colour &H0000C0 (ASS BBGGRR = red) — pixels below the body should be
    # red-dominant, not white.
    col = render("ex-colour", "{" + POS + BS + "extrude(16,90,&H0000C0&,100)}" + TEXT)
    fx0b, fy0b, fx1b, fy1b = bbox(flat)
    below = [px for x, y, px in col["nonzero"] if y > fy1b + 2]
    assert below, "custom colour: no extrusion ink below body"
    reddominant = sum(1 for px in below if px[0] > px[1] + 40 and px[0] > px[2] + 40)
    assert reddominant > len(below) * 0.8,         "custom colour: extrusion not red-dominant (%d/%d)" % (reddominant, len(below))

    # 9. fade gradient: far extrusion darker than near. split the below-body
    # ink into near band (first 5 rows) and far band (last 5 rows), compare
    # mean red channel of fully opaque pixels.
    colf = render("ex-fade", "{" + POS + BS + "extrude(16,90,&H0000C0&,25)}" + TEXT)
    belowf = sorted([(y, px) for x, y, px in colf["nonzero"] if y > fy1b + 2 and px[3] > 200])
    assert len(belowf) > 20, "fade: too little extrusion ink"
    ys = [y for y, px in belowf]
    ymin, ymax = min(ys), max(ys)
    near = [px[0] for y, px in belowf if y <= ymin + 4]
    far = [px[0] for y, px in belowf if y >= ymax - 4]
    assert near and far, "fade: bands empty"
    mnear = sum(near) / len(near)
    mfar = sum(far) / len(far)
    assert mfar < mnear * 0.75,         "fade: far not darker (near %.0f far %.0f)" % (mnear, mfar)

    # 10. uniform default: fade omitted (100) keeps near and far alike.
    colu = render("ex-uniform", "{" + POS + BS + "extrude(16,90,&H0000C0&)}" + TEXT)
    belowu = sorted([(y, px) for x, y, px in colu["nonzero"] if y > fy1b + 2 and px[3] > 200])
    if len(belowu) > 20:
        ysu = [y for y, px in belowu]
        nearu = [px[0] for y, px in belowu if y <= min(ysu) + 4]
        faru = [px[0] for y, px in belowu if y >= max(ysu) - 4]
        if nearu and faru:
            mu_n = sum(nearu) / len(nearu)
            mu_f = sum(faru) / len(faru)
            assert mu_f > mu_n * 0.6,                 "uniform: far should stay bright (near %.0f far %.0f)" % (mu_n, mu_f)

    print("extrude tests passed")


run()
