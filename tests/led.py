# Regression tests for the LED lamp-bead matrix effect.
# Validates: horizontal/vertical density are independently wired, bead size is
# monotonic, round/square shapes differ, the built-in halo expands the event,
# \glowc tints the halo, \t animates bead size, and \led0 is bit-exact off.

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render, render_frames  # noqa: E402

BS = chr(92)


def mean_rgb(pixels):
    if not pixels:
        return (0.0, 0.0, 0.0)
    return tuple(sum(px[i] for px in pixels) / float(len(pixels)) for i in range(3))


def run():
    if len(sys.argv) != 3:
        print("usage: led.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    failures = []

    def check(cond, label):
        if not cond:
            failures.append(label)

    pre = "{" + BS + "an5" + BS + "pos(320,180)" + BS + "fs90"

    try:
        flat = render(renderer, fontdir, workdir, "led-flat", pre + "}LED")
        off = render(renderer, fontdir, workdir, "led-off", pre + BS + "led0}LED")
        check(off["hash"] == flat["hash"] and off["alpha_sum"] == flat["alpha_sum"],
              "led0 must be bit-identical to flat (%s vs %s)" % (off["hash"][:12], flat["hash"][:12]))

        roundled = render(renderer, fontdir, workdir, "led-round", pre + BS + "led(24,12,4,0)}LED")
        square = render(renderer, fontdir, workdir, "led-square", pre + BS + "led(24,12,4,1)}LED")
        check(roundled["hash"] != flat["hash"] and roundled["alpha_sum"] > 0,
              "round LED did not render")
        check(square["hash"] != roundled["hash"],
              "square and round LED output must differ")
        check(square["alpha_sum"] > roundled["alpha_sum"] * 1.05,
              "square beads should cover more area than round beads (%d vs %d)" %
              (square["alpha_sum"], roundled["alpha_sum"]))

        # Density is independently controllable on both axes. Disable the halo
        # for these measurements so the comparison reflects the beads themselves.
        x12 = render(renderer, fontdir, workdir, "led-x12", pre + BS + "led(12,12,4,0,0)}LED")
        x24 = render(renderer, fontdir, workdir, "led-x24", pre + BS + "led(24,12,4,0,0)}LED")
        y6 = render(renderer, fontdir, workdir, "led-y6", pre + BS + "led(24,6,4,0,0)}LED")
        y24 = render(renderer, fontdir, workdir, "led-y24", pre + BS + "led(24,24,4,0,0)}LED")
        check(x24["alpha_sum"] > x12["alpha_sum"] * 1.4,
              "horizontal count is not monotonic (%d vs %d)" % (x24["alpha_sum"], x12["alpha_sum"]))
        check(y6["alpha_sum"] < x24["alpha_sum"] < y24["alpha_sum"],
              "vertical count is not monotonic (%d < %d < %d)" %
              (y6["alpha_sum"], x24["alpha_sum"], y24["alpha_sum"]))

        size2 = render(renderer, fontdir, workdir, "led-size2", pre + BS + "led(24,12,2,0,0)}LED")
        size5 = render(renderer, fontdir, workdir, "led-size5", pre + BS + "led(24,12,5,0,0)}LED")
        check(size5["alpha_sum"] > size2["alpha_sum"] * 2.0,
              "bead size is not monotonic (%d vs %d)" % (size5["alpha_sum"], size2["alpha_sum"]))

        soft = render(renderer, fontdir, workdir, "led-soft", pre + BS + "led(24,12,4,0,0,2)}LED")
        check(soft["hash"] != x24["hash"], "LED edge softness parameter did not change output")
        check(soft["alpha_sum"] > x24["alpha_sum"],
              "positive LED edge softness should add a transition fringe (%d vs %d)" %
              (soft["alpha_sum"], x24["alpha_sum"]))

        noglow = x24
        check(roundled["alpha_sum"] > noglow["alpha_sum"] * 1.2,
              "built-in halo should add substantial light (%d vs %d)" %
              (roundled["alpha_sum"], noglow["alpha_sum"]))
        check(roundled["width"] > noglow["width"] and roundled["height"] > noglow["height"],
              "built-in halo should expand the rendered bbox (%sx%s vs %sx%s)" %
              (roundled["width"], roundled["height"], noglow["width"], noglow["height"]))

        redhalo = render(renderer, fontdir, workdir, "led-redhalo",
                         pre + BS + "glowc&H000000FF&" + BS + "led(24,12,4,0)}LED")
        halo = [px for x, y, px in redhalo["nonzero"] if 0 < px[3] < 80]
        mr, mg, mb = mean_rgb(halo)
        check(len(halo) > 100 and mr > mg + 80 and mr > mb + 80,
              "glowc does not tint the LED halo (mean %.1f,%.1f,%.1f over %d px)" %
              (mr, mg, mb, len(halo)))

        animated = render_frames(renderer, fontdir, workdir, "led-animated",
                                 pre + BS + "led(24,12,1,0,0)" + BS +
                                 "t(0,400," + BS + "led(24,12,5,0,0))}LED")
        check(len(animated) >= 3 and len(set(f["hash"] for f in animated)) >= 3,
              "LED bead size did not animate frame-to-frame")
        check(animated[-1]["alpha_sum"] > animated[0]["alpha_sum"] * 2.0,
              "animated bead size alpha is not monotonic (%d -> %d)" %
              (animated[0]["alpha_sum"], animated[-1]["alpha_sum"]))
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("led: FAIL")
        for failure in failures:
            print("  -", failure)
        return 1
    print("led: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(run())
