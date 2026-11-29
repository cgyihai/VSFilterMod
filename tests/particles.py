# -*- coding: utf-8 -*-
"""particles regression: scatter displacement, direction control, shape
differentiation, amount-zero bit-exact passthrough, determinism, size
scaling, vanish stagger."""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render_frames

bs = chr(92)


def bbox(f):
    xs = [x for x, y, px in f["nonzero"]]
    ys = [y for x, y, px in f["nonzero"]]
    return min(xs), min(ys), max(xs), max(ys)


def main():
    renderer = sys.argv[1] if len(sys.argv) > 1 else "vsfmrender"
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    workdir = sys.argv[2] if len(sys.argv) > 2 else "particles-test"
    failures = []

    def check(ok, msg):
        if not ok:
            failures.append(msg)

    POS = bs + "pos(320,180)" + bs + "an5" + bs + "fs64" + bs + "bord0" + bs + "shad0"
    TEXT = "PARTICLE"

    def render(name, body):
        return render_frames(renderer, fontdir, workdir, name, body)

    flat = render("pp-flat", "{" + POS + "}" + TEXT)[0]
    fx0, fy0, fx1, fy1 = bbox(flat)
    fink = len(flat["nonzero"])

    # 1. amount 0 is bit-exact passthrough (gather end state continuity)
    zero = render("pp-zero", "{" + POS + bs + "particles(0,0,5,90,60,50,2,30,0)}" + TEXT)[0]
    check(zero["nonzero"] == flat["nonzero"], "amount(0): not bit-exact passthrough")

    # 2. scatter expands the ink bbox beyond the flat text
    sc = render("pp-scatter", "{" + POS + bs + "particles(60,0,5,90,120,50,2,0,0)}" + TEXT)[0]
    sx0, sy0, sx1, sy1 = bbox(sc)
    span_f = max(fx1 - fx0, fy1 - fy0)
    span_s = max(sx1 - sx0, sy1 - sy0)
    check(span_s > span_f + 30, "scatter: bbox did not expand (%d vs %d)" % (span_s, span_f))

    # 3. direction control: angle 0 throws ink rightward, 180 leftward
    right = render("pp-right", "{" + POS + bs + "particles(60,0,5,0,10,50,2,0,0)}" + TEXT)[0]
    left = render("pp-left", "{" + POS + bs + "particles(60,0,5,180,10,50,2,0,0)}" + TEXT)[0]
    rx1 = max(x for x, y, px in right["nonzero"])
    lx0 = min(x for x, y, px in left["nonzero"])
    check(rx1 > fx1 + 20, "direction: angle 0 did not extend right (%d vs %d)" % (rx1, fx1))
    check(lx0 < fx0 - 20, "direction: angle 180 did not extend left (%d vs %d)" % (lx0, fx0))

    # 4. shapes differ: star coverage < circle coverage < square coverage at
    # the same nominal size (concavity ordering)
    inks = {}
    for shp, nm in ((0, "sq"), (1, "ci"), (2, "st")):
        fr = render("pp-sh" + nm, "{" + POS + bs + "particles(30," + str(shp) + ",6,90,60,50,3,0,0)}" + TEXT)[0]
        inks[shp] = len(fr["nonzero"])
    check(inks[0] > inks[1] > inks[2],
          "shapes: coverage ordering violated sq=%d ci=%d st=%d" % (inks[0], inks[1], inks[2]))

    # 5. particle size: at wide scatter particles rarely overlap, so the
    # longest contiguous inked run in any row tracks the particle diameter.
    def maxrun(f):
        rows = {}
        for x, y, px in f["nonzero"]:
            rows.setdefault(y, []).append(x)
        best = 0
        for y, xs in rows.items():
            xs.sort()
            run = 1
            for i in range(1, len(xs)):
                if xs[i] == xs[i - 1] + 1:
                    run += 1
                    if run > best:
                        best = run
                else:
                    run = 1
        return best
    small = render("pp-sm", "{" + POS + bs + "particles(70,0,3,90,120,0,3,0,0)}" + TEXT)[0]
    big = render("pp-big", "{" + POS + bs + "particles(70,0,9,90,120,0,9,0,0)}" + TEXT)[0]
    r_small, r_big = maxrun(small), maxrun(big)
    check(r_big >= r_small + 4, "size: larger particles not coarser (run %d vs %d)" % (r_big, r_small))

    # 6. vanish stagger: at high amount with tight stagger+fade most ink is
    # gone; fade 0 keeps everything visible
    frg = render("pp-gone", "{" + POS + bs + "particles(60,0,5,90,60,60,2,30,0)}" + TEXT)
    frk = render("pp-kept", "{" + POS + bs + "particles(60,0,5,90,60,60,2,0,0)}" + TEXT)
    ink_gone = len(frg[0]["nonzero"]) if frg else 0
    ink_kept = len(frk[0]["nonzero"]) if frk else 0
    check(ink_kept > 0 and ink_gone < ink_kept * 0.6,
          "vanish: fade did not remove ink (%d vs %d)" % (ink_gone, ink_kept))

    # 7. determinism
    again = render("pp-scatter2", "{" + POS + bs + "particles(60,0,5,90,120,50,2,0,0)}" + TEXT)[0]
    check(again["nonzero"] == sc["nonzero"], "determinism")

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: particles scatter/direction/shapes/size/vanish/passthrough verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
