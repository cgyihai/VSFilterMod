# Regression tests for the contour-line and parallel-stripe fill effects.
# Validates: disable/shorthand parsing, width/gap/count direction, contour
# rings crossing enclosed counters, stripe orientation/count, two-colour
# secondary-base mode, and \t animation.

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render, render_frames  # noqa: E402

BS = chr(92)


def row_alpha(frame):
    return [sum(row[i] for i in range(3, len(row), 4)) for row in frame["pixels"]]


def centre_alpha(frame, fx0, fx1, fy0, fy1):
    w, h = frame["width"], frame["height"]
    x0, x1 = int(w * fx0), int(w * fx1)
    y0, y1 = int(h * fy0), int(h * fy1)
    return sum(frame["pixels"][y][x * 4 + 3]
               for y in range(y0, y1) for x in range(x0, x1))


def run():
    if len(sys.argv) != 3:
        print("usage: linefx.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    failures = []

    def check(cond, label):
        if not cond:
            failures.append(label)

    textpre = "{" + BS + "an5" + BS + "pos(320,180)" + BS + "fs90" + BS + "bord0" + BS + "shad0"
    rectpre = "{" + BS + "an7" + BS + "pos(100,100)" + BS + "bord0" + BS + "shad0"
    drawing = "m 0 0 l 100 0 100 100 0 100"

    def rect(tag):
        return rectpre + tag + BS + "p1}" + drawing

    try:
        flat_text = render(renderer, fontdir, workdir, "lx-flat-text", textpre + "}A0")
        coff = render(renderer, fontdir, workdir, "lx-coff", textpre + BS + "contour0}A0")
        soff = render(renderer, fontdir, workdir, "lx-soff", textpre + BS + "stripe0}A0")
        check(coff["hash"] == flat_text["hash"] and coff["alpha_sum"] == flat_text["alpha_sum"],
              "contour0 must be bit-identical to flat")
        check(soff["hash"] == flat_text["hash"] and soff["alpha_sum"] == flat_text["alpha_sum"],
              "stripe0 must be bit-identical to flat")

        cshort = render(renderer, fontdir, workdir, "lx-cshort", textpre + BS + "contour2}A0")
        cparen = render(renderer, fontdir, workdir, "lx-cparen", textpre + BS + "contour(2)}A0")
        sshort = render(renderer, fontdir, workdir, "lx-sshort", textpre + BS + "stripe4}A0")
        sparen = render(renderer, fontdir, workdir, "lx-sparen", textpre + BS + "stripe(4)}A0")
        check(cshort["hash"] == cparen["hash"], "contour numeric shorthand does not match parenthesised form")
        check(sshort["hash"] == sparen["hash"], "stripe numeric shorthand does not match parenthesised form")

        flatrect = render(renderer, fontdir, workdir, "lx-flat-rect", rect(""))
        cw2 = render(renderer, fontdir, workdir, "lx-cw2", rect(BS + "contour(2,2,1)"))
        cw4 = render(renderer, fontdir, workdir, "lx-cw4", rect(BS + "contour(4,2,1)"))
        cc1 = render(renderer, fontdir, workdir, "lx-cc1", rect(BS + "contour(2,2,1)"))
        cc3 = render(renderer, fontdir, workdir, "lx-cc3", rect(BS + "contour(2,2,3)"))
        cg1 = render(renderer, fontdir, workdir, "lx-cg1", rect(BS + "contour(2,1,0)"))
        cg6 = render(renderer, fontdir, workdir, "lx-cg6", rect(BS + "contour(2,6,0)"))
        check(0 < cw2["alpha_sum"] < flatrect["alpha_sum"],
              "contour did not replace the rectangle with sparse lines")
        check(cw4["alpha_sum"] > cw2["alpha_sum"] * 1.5,
              "contour width is not monotonic (%d vs %d)" % (cw4["alpha_sum"], cw2["alpha_sum"]))
        check(cc3["alpha_sum"] > cc1["alpha_sum"] * 2.0,
              "contour count is not monotonic (%d vs %d)" % (cc3["alpha_sum"], cc1["alpha_sum"]))
        check(cg1["alpha_sum"] > cg6["alpha_sum"] * 1.5,
              "contour gap does not control spacing (%d vs %d)" % (cg1["alpha_sum"], cg6["alpha_sum"]))

        holeflat = render(renderer, fontdir, workdir, "lx-hole-flat", textpre + BS + "fs150}O")
        holecontour = render(renderer, fontdir, workdir, "lx-hole-contour",
                             textpre + BS + "fs150" + BS + "contour(2,2,6)}O")
        hfcentre = centre_alpha(holeflat, 0.35, 0.65, 0.35, 0.65)
        hccentre = centre_alpha(holecontour, 0.35, 0.65, 0.35, 0.65)
        check(hfcentre == 0 and hccentre > 1500,
              "contour rings do not reconstruct enclosed counters (flat %d, contour %d)" % (hfcentre, hccentre))

        canim = render_frames(renderer, fontdir, workdir, "lx-canim",
                              textpre + BS + "contour(1,2,2)" + BS +
                              "t(0,400," + BS + "contour(4,2,2))}A")
        check(len(canim) >= 3 and len(set(f["hash"] for f in canim)) >= 3,
              "contour width did not animate frame-to-frame")
        check(canim[-1]["alpha_sum"] > canim[0]["alpha_sum"],
              "animated contour alpha is not monotonic (%d -> %d)" %
              (canim[0]["alpha_sum"], canim[-1]["alpha_sum"]))

        s0 = render(renderer, fontdir, workdir, "lx-s0", rect(BS + "stripe(5,5,0,0,0)"))
        s90 = render(renderer, fontdir, workdir, "lx-s90", rect(BS + "stripe(5,5,90,0,0)"))
        rows0 = row_alpha(s0)
        rows90 = row_alpha(s90)
        check(len(set(rows0[:10])) > 1,
              "angle 0 should produce horizontal row stripes")
        check(len(set(rows90[:10])) == 1,
              "angle 90 should produce vertical column stripes (uniform row totals)")
        check(s0["hash"] != s90["hash"], "stripe angle does not change output")

        sw4 = render(renderer, fontdir, workdir, "lx-sw4", rect(BS + "stripe(4,6,0,0,0)"))
        sw8 = render(renderer, fontdir, workdir, "lx-sw8", rect(BS + "stripe(8,6,0,0,0)"))
        sg2 = render(renderer, fontdir, workdir, "lx-sg2", rect(BS + "stripe(4,2,0,0,0)"))
        sg8 = render(renderer, fontdir, workdir, "lx-sg8", rect(BS + "stripe(4,8,0,0,0)"))
        check(sw8["alpha_sum"] > sw4["alpha_sum"] * 1.3,
              "stripe width is not monotonic (%d vs %d)" % (sw8["alpha_sum"], sw4["alpha_sum"]))
        check(sg2["alpha_sum"] > sg8["alpha_sum"] * 1.3,
              "stripe gap does not control spacing (%d vs %d)" % (sg2["alpha_sum"], sg8["alpha_sum"]))

        sc1 = render(renderer, fontdir, workdir, "lx-sc1", rect(BS + "stripe(4,6,0,1,0)"))
        sc2 = render(renderer, fontdir, workdir, "lx-sc2", rect(BS + "stripe(4,6,0,2,0)"))
        sc3 = render(renderer, fontdir, workdir, "lx-sc3", rect(BS + "stripe(4,6,0,3,0)"))
        sunlim = render(renderer, fontdir, workdir, "lx-sunlim", rect(BS + "stripe(4,6,0,0,0)"))
        check(sc1["alpha_sum"] < sc2["alpha_sum"] < sc3["alpha_sum"] < sunlim["alpha_sum"],
              "stripe count is not monotonic (%d,%d,%d,%d)" %
              (sc1["alpha_sum"], sc2["alpha_sum"], sc3["alpha_sum"], sunlim["alpha_sum"]))

        scut = render(renderer, fontdir, workdir, "lx-scut", textpre + BS + "stripe(5,5,45,0,0)}H")
        sbase = render(renderer, fontdir, workdir, "lx-sbase", textpre + BS + "stripe(5,5,45,0,1)}H")
        sflat = render(renderer, fontdir, workdir, "lx-sflat", textpre + "}H")
        check(scut["alpha_sum"] < sflat["alpha_sum"],
              "transparent stripe mode should reduce alpha")
        check(sbase["alpha_sum"] == sflat["alpha_sum"] and sbase["hash"] != sflat["hash"],
              "secondary-base stripe mode should preserve silhouette alpha exactly")
        redcut = sum(1 for x, y, px in scut["nonzero"]
                     if px[3] > 200 and px[0] > 180 and px[1] < 80 and px[2] < 80)
        redbase = sum(1 for x, y, px in sbase["nonzero"]
                      if px[3] > 200 and px[0] > 180 and px[1] < 80 and px[2] < 80)
        check(redcut == 0 and redbase > 100,
              "secondary colour base is not visible in stripe gaps (cut %d, base %d)" % (redcut, redbase))

        strans = render(renderer, fontdir, workdir, "lx-strans",
                        textpre + BS + "2a&HFF&" + BS + "stripe(5,5,45,0,1)}H")
        check(strans["alpha_sum"] < sbase["alpha_sum"] * 0.80,
              "fully transparent secondary stripe base should not stay opaque (%d vs %d)" %
              (strans["alpha_sum"], sbase["alpha_sum"]))
        check(abs(strans["alpha_sum"] - scut["alpha_sum"]) <= max(32, scut["alpha_sum"] // 20),
              "transparent secondary base should match transparent-gap alpha closely (%d vs %d)" %
              (strans["alpha_sum"], scut["alpha_sum"]))

        sanim = render_frames(renderer, fontdir, workdir, "lx-sanim",
                              textpre + BS + "stripe(1,5,0,0,0)" + BS +
                              "t(0,400," + BS + "stripe(5,5,0,0,0))}H")
        check(len(sanim) >= 3 and len(set(f["hash"] for f in sanim)) >= 3,
              "stripe width did not animate frame-to-frame")
        check(sanim[-1]["alpha_sum"] > sanim[0]["alpha_sum"],
              "animated stripe alpha is not monotonic (%d -> %d)" %
              (sanim[0]["alpha_sum"], sanim[-1]["alpha_sum"]))
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("linefx: FAIL")
        for failure in failures:
            print("  -", failure)
        return 1
    print("linefx: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(run())
