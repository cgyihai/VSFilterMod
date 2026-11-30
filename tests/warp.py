# Regression tests for \warp(x0,y0,x1,y1,cols,rows,nodes...) mesh warp (patch m054).
#
#   * identity grid  -> ink identical to the unwarped render
#   * all nodes translated by (dx,dy) -> ink translated exactly
#   * nodes scaled 1.5x about the frame centre -> ink bbox width x1.5
#   * text outside the mesh follows the nearest border rigidly (no tearing)

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render_frames  # noqa: E402

BS = chr(92)

if len(sys.argv) != 3:
    print("usage: warp.py <vsfmrender> <workdir>")
    sys.exit(2)
RENDERER, WORK = sys.argv[1:]
FONTDIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "consistency", "fonts")
TEXT = "ABCDEFGHIJKLMNOP"
POS = BS + "pos(320,180)" + BS + "an5"
RECT = (0, 0, 640, 360)
COLS, ROWS = 3, 3


def bbox(frame):
    xs = [p[0] for p in frame["nonzero"]]
    ys = [p[1] for p in frame["nonzero"]]
    return min(xs), min(ys), max(xs), max(ys)


def centroid(frame):
    xs = [p[0] for p in frame["nonzero"]]
    ys = [p[1] for p in frame["nonzero"]]
    return sum(xs) / float(len(xs)), sum(ys) / float(len(ys))


def render(name, body):
    frames = render_frames(RENDERER, FONTDIR, WORK, name, body)
    assert frames, name + ": no frames"
    return frames[0]


def warp_tag(fx, fy, ox, oy, rect=RECT):
    x0, y0, x1, y1 = rect
    nodes = []
    for j in range(ROWS):
        for i in range(COLS):
            gx = x0 + (x1 - x0) * i / (COLS - 1.0)
            gy = y0 + (y1 - y0) * j / (ROWS - 1.0)
            nodes.append("%.2f,%.2f" % (gx * fx + ox, gy * fy + oy))
    return BS + "warp(%d,%d,%d,%d,%d,%d,%s)" % (x0, y0, x1, y1, COLS, ROWS, ",".join(nodes))


def run():
    flat = render("warp-flat", "{" + POS + "}" + TEXT)
    ident = render("warp-ident", "{" + POS + warp_tag(1, 1, 0, 0) + "}" + TEXT)
    b0, b1 = bbox(flat), bbox(ident)
    assert all(abs(a - b) <= 1 for a, b in zip(b0, b1)), "identity warp moved ink: %s vs %s" % (b0, b1)

    shifted = render("warp-shift", "{" + POS + warp_tag(1, 1, 30, 10) + "}" + TEXT)
    cx0, cy0 = centroid(flat)
    cx1, cy1 = centroid(shifted)
    assert abs((cx1 - cx0) - 30) < 1.5 and abs((cy1 - cy0) - 10) < 1.5, "shift (%.2f,%.2f)" % (cx1 - cx0, cy1 - cy0)

    big = render("warp-scale", "{" + POS + warp_tag(1.5, 1.5, -160, -90) + "}" + TEXT)
    wf = b0[2] - b0[0]
    wb = bbox(big)[2] - bbox(big)[0]
    assert 1.35 < wb / float(max(wf, 1)) < 1.65, "scaled width ratio %.2f" % (wb / float(max(wf, 1)))

    # Mesh smaller than the text: the parts outside move rigidly with the border.
    small = (280, 160, 360, 200)
    out = render("warp-outside", "{" + POS + warp_tag(1, 1, 20, 0, small) + "}" + TEXT)
    ob = bbox(out)
    assert ob[2] - ob[0] > 0.9 * wf, "text outside the mesh must not collapse"
    print("warp.py ok")


run()
