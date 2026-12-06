# Regression: fractional \fscx / \fscy / \fs values must not be truncated to integers.
# Tracking data (Aegisub-Motion etc.) emits values like \fscx103.47; truncating them makes
# scaling advance in whole-percent steps and look jerky.

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glow import render  # noqa: E402

BS = chr(92)


def main():
    if len(sys.argv) != 3:
        print("usage: fscfrac.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    pre = "{" + BS + "an5" + BS + "pos(320,180)" + BS + "bord0" + BS + "shad0"
    fails = []

    def r(name, tag):
        return render(renderer, fontdir, workdir, name, pre + tag + "}Hello")

    base = r("fscx100", BS + "fs60" + BS + "fscx100")
    # Every one of these used to collapse onto the integer value below it.
    steps = [r("fscx%d" % i, BS + "fs60" + BS + "fscx" + v) for i, v in enumerate(["100.3", "100.6", "100.9"])]
    if all(s["hash"] == base["hash"] for s in steps):
        fails.append("fractional " + BS + "fscx is truncated to an integer")
    hashes = {base["hash"]} | {s["hash"] for s in steps}
    if len(hashes) < 3:
        fails.append("fractional " + BS + "fscx steps do not produce distinct frames (%d distinct of 4)" % len(hashes))

    y_base = r("fscy100", BS + "fs60" + BS + "fscy100")
    y_frac = r("fscy101_4", BS + "fs60" + BS + "fscy101.4")
    y_int = r("fscy101", BS + "fs60" + BS + "fscy101")
    if y_frac["hash"] == y_base["hash"]:
        fails.append("fractional " + BS + "fscy is truncated to an integer")
    if y_frac["hash"] == y_int["hash"]:
        fails.append(BS + "fscy101.4 must differ from " + BS + "fscy101")

    s60 = r("fs60", BS + "fs60")
    s605 = r("fs60_5", BS + "fs60.5")
    if s605["hash"] == s60["hash"]:
        fails.append("fractional " + BS + "fs is truncated to an integer")

    rel = r("fs_rel", BS + "fs60" + BS + "fs+1.5")
    rel_int = r("fs_rel_int", BS + "fs60" + BS + "fs+1")
    if rel["hash"] == rel_int["hash"]:
        fails.append("fractional relative " + BS + "fs+1.5 equals " + BS + "fs+1")

    if fails:
        print("fscfrac: FAIL")
        for f in fails:
            print("  -", f)
        return 1
    print("fscfrac: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
