# Regression tests for the flat pixel-block reconstruction effect.
# Validates: disable/shorthand parsing, square-default semantics, round/square
# shapes, size/gap/count/threshold direction, and \t animation.

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render, render_frames  # noqa: E402

BS = chr(92)


def run():
    if len(sys.argv) != 3:
        print("usage: pixel.py <vsfmrender> <workdir>")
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
        flat_text = render(renderer, fontdir, workdir, "px-flat-text", textpre + "}PIXEL")
        off = render(renderer, fontdir, workdir, "px-off", textpre + BS + "pixel0}PIXEL")
        check(off["hash"] == flat_text["hash"] and off["alpha_sum"] == flat_text["alpha_sum"],
              "pixel0 must be bit-identical to flat")

        bare = render(renderer, fontdir, workdir, "px-bare", textpre + BS + "pixel}PIXEL")
        default_square = render(renderer, fontdir, workdir, "px-default-square",
                                textpre + BS + "pixel(4,1,1,0,0,20)}PIXEL")
        default_round = render(renderer, fontdir, workdir, "px-default-round",
                               textpre + BS + "pixel(4,0,1,0,0,20)}PIXEL")
        check(bare["hash"] != flat_text["hash"] and bare["alpha_sum"] > 0,
              "bare pixel did not render a pixelated event")
        check(bare["hash"] == default_square["hash"],
              "bare pixel must use square-shape defaults")
        check(bare["hash"] != default_round["hash"],
              "default square output must differ from round shape")

        short = render(renderer, fontdir, workdir, "px-short", textpre + BS + "pixel4}PIXEL")
        paren = render(renderer, fontdir, workdir, "px-paren", textpre + BS + "pixel(4)}PIXEL")
        check(short["hash"] == paren["hash"],
              "pixel numeric shorthand does not match parenthesised form")
        check(short["hash"] != flat_text["hash"],
              "pixel shorthand did not activate the effect")

        flatrect = render(renderer, fontdir, workdir, "px-flat-rect", rect(""))
        square = render(renderer, fontdir, workdir, "px-square", rect(BS + "pixel(6,1,0,10,10,0)"))
        round_ = render(renderer, fontdir, workdir, "px-round", rect(BS + "pixel(6,0,0,10,10,0)"))
        check(0 < square["alpha_sum"] < flatrect["alpha_sum"],
              "pixel blocks did not replace the solid rectangle with a sparse lattice")
        check(square["hash"] != round_["hash"],
              "square and round pixel shapes must differ")
        check(square["alpha_sum"] > round_["alpha_sum"] * 1.10,
              "square pixels should cover more area than round pixels (%d vs %d)" %
              (square["alpha_sum"], round_["alpha_sum"]))

        size3 = render(renderer, fontdir, workdir, "px-size3", rect(BS + "pixel(3,1,0,10,10,0)"))
        size7 = render(renderer, fontdir, workdir, "px-size7", rect(BS + "pixel(7,1,0,10,10,0)"))
        check(size7["alpha_sum"] > size3["alpha_sum"] * 2.0,
              "pixel size is not monotonic (%d vs %d)" %
              (size7["alpha_sum"], size3["alpha_sum"]))

        gap0 = render(renderer, fontdir, workdir, "px-gap0", rect(BS + "pixel(4,1,0,10,10,0)"))
        gap8 = render(renderer, fontdir, workdir, "px-gap8", rect(BS + "pixel(4,1,8,10,10,0)"))
        check(gap0["alpha_sum"] > gap8["alpha_sum"] * 1.5,
              "pixel gap does not preserve clear spacing (%d vs %d)" %
              (gap0["alpha_sum"], gap8["alpha_sum"]))

        count5 = render(renderer, fontdir, workdir, "px-count5", rect(BS + "pixel(2,1,0,5,5,0)"))
        count20 = render(renderer, fontdir, workdir, "px-count20", rect(BS + "pixel(2,1,0,20,20,0)"))
        check(count20["alpha_sum"] > count5["alpha_sum"] * 2.0,
              "pixel count is not monotonic (%d vs %d)" %
              (count20["alpha_sum"], count5["alpha_sum"]))

        xwide = render(renderer, fontdir, workdir, "px-xwide", rect(BS + "pixel(2,1,0,20,5,0)"))
        ywide = render(renderer, fontdir, workdir, "px-ywide", rect(BS + "pixel(2,1,0,5,20,0)"))
        check(xwide["hash"] != ywide["hash"],
              "horizontal and vertical pixel counts are not independently wired")

        th0 = render(renderer, fontdir, workdir, "px-th0", textpre + BS + "pixel(5,1,1,0,0,0)}A")
        # A very high threshold may legitimately quantize the whole glyph away;
        # that empty output is still proof of the threshold semantics.
        th90 = render(renderer, fontdir, workdir, "px-th90", textpre + BS + "pixel(5,1,1,0,0,90)}A",
                      allow_empty=True)
        th90_alpha = th90["alpha_sum"] if th90 else 0
        check(th90_alpha < th0["alpha_sum"],
              "coverage threshold does not control which pixels light (%d vs %d)" %
              (th90_alpha, th0["alpha_sum"]))

        animated = render_frames(renderer, fontdir, workdir, "px-animated",
                                 textpre + BS + "pixel(2,1,1,0,0,20)" + BS +
                                 "t(0,400," + BS + "pixel(7,1,1,0,0,20))}A")
        check(len(animated) >= 3 and len(set(f["hash"] for f in animated)) >= 3,
              "pixel size did not animate frame-to-frame")
        check(animated[-1]["alpha_sum"] > animated[0]["alpha_sum"],
              "animated pixel size alpha is not monotonic (%d -> %d)" %
              (animated[0]["alpha_sum"], animated[-1]["alpha_sum"]))
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("pixel: FAIL")
        for failure in failures:
            print("  -", failure)
        return 1
    print("pixel: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(run())
