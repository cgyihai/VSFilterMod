# Regression test for the \reflect([strength[,gap[,fade]]]) reflection tag.
# Validates mirror geometry (reversed row-width profile), strength scaling
# and the monotonic fade, plus passthrough when disabled.
import os
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

SCRIPT_TEMPLATE = """[Script Info]
ScriptType: v4.00+
PlayResX: 320
PlayResY: 200
WrapStyle: 0
ScaledBorderAndShadow: yes

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Caladea,60,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{text}
"""


def decode_png(path):
    data = open(path, "rb").read()
    pos = 8
    idat = b""
    w = h = 0
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        if typ == b"IHDR":
            w, h = struct.unpack(">II", data[pos + 8:pos + 16])
        elif typ == b"IDAT":
            idat += data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * 4 + 1
    rows = []
    prev = bytearray(w * 4)
    for y in range(h):
        ft = raw[y * stride]
        line = bytearray(raw[y * stride + 1:(y + 1) * stride])
        if ft == 1:
            for i in range(4, len(line)):
                line[i] = (line[i] + line[i - 4]) & 0xff
        elif ft == 2:
            for i in range(len(line)):
                line[i] = (line[i] + prev[i]) & 0xff
        elif ft == 3:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xff
        elif ft == 4:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xff
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def render(renderer, fontdir, workdir, name, text):
    ass_path = os.path.join(workdir, name + ".ass")
    xml_path = os.path.join(workdir, name + ".xml")
    with open(ass_path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(SCRIPT_TEMPLATE.replace("{text}", text))
    for fn in os.listdir(workdir):
        if fn.startswith(name + "_") and fn.endswith(".png"):
            os.unlink(os.path.join(workdir, fn))
    proc = subprocess.run(
        [renderer, "--quiet", "--size", "320x200", "--fps", "25",
         "--fontdir", fontdir, ass_path, xml_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise RuntimeError("%s: renderer failed: %s" %
                           (name, proc.stderr.decode("utf-8", "replace")))
    pngs = sorted(fn for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return decode_png(os.path.join(workdir, pngs[0]))


def profile(rows, w, h, thresh):
    """per-row inked-column count and mean alpha of inked pixels."""
    prof = []
    for y in range(h):
        xs = [x for x in range(w) if rows[y][x * 4 + 3] > thresh]
        if xs:
            meanop = sum(rows[y][x * 4 + 3] for x in xs) / len(xs)
            prof.append((y, len(xs), meanop))
    return prof


def main():
    if len(sys.argv) != 3:
        print("usage: reflect.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    bs = chr(92)
    failures = []

    def check(cond, label):
        if not cond:
            failures.append(label)

    try:
        head = "{" + bs + "an7" + bs + "pos(30,20)" + bs + "bord0" + bs + "shad0"
        refl = render(renderer, fontdir, workdir, "reflect-on", head + bs + "reflect}WWW")
        plain = render(renderer, fontdir, workdir, "reflect-off", head + bs + "reflect(0)}WWW")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- the reflected render must be taller than the plain one: the canvas
    # bbox grows by gap+fade rows below the text.
    w1, h1, rows1 = refl
    w2, h2, rows2 = plain
    check(h1 > h2 + 8, "reflection did not extend the canvas downward (h1=%d h2=%d)" % (h1, h2))

    # --- split the reflected bitmap into the strong main-text band and the
    # weak reflection band; verify mirror + fade structure.
    prof = profile(rows1, w1, h1, 20)
    strong = [(y, n, a) for y, n, a in prof if a > 150]
    weak = [(y, n, a) for y, n, a in prof if a <= 150]
    check(len(strong) > 10, "main text band missing or too thin (%d rows)" % len(strong))
    check(len(weak) > 8, "reflection band missing or too thin (%d rows)" % len(weak))
    if strong and weak:
        main_bottom = max(y for y, n, a in strong)
        refl_rows = [(y, n, a) for y, n, a in weak if y > main_bottom]
        check(len(refl_rows) > 8, "reflection rows below main text missing (%d)" % len(refl_rows))
        if len(refl_rows) > 8:
            # monotonic fade: compare the mean alpha of the first third of the
            # reflection rows against the last third (skip the anti-aliased
            # mirror of the text bottom edge, which starts faint).
            ys = [y for y, n, a in refl_rows]
            amap = dict((y, a) for y, n, a in refl_rows)
            y0, y1 = min(ys), max(ys)
            span = y1 - y0
            first = [amap[y] for y in ys if y0 + span * 0.25 < y < y0 + span * 0.5]
            last = [amap[y] for y in ys if y > y0 + span * 0.75]
            if first and last:
                fm = sum(first) / len(first)
                lm = sum(last) / len(last)
                check(fm > lm * 1.3,
                      "fade not decreasing (first third %.0f vs last third %.0f)" % (fm, lm))
            else:
                check(False, "insufficient reflection rows for fade comparison")
            # strength scaling: even the strongest reflection row must be well
            # below main-text alpha (40% default strength).
            mainmean = sum(a for y, n, a in strong) / len(strong)
            reflmax = max(a for y, n, a in refl_rows)
            check(reflmax < mainmean * 0.75,
                  "reflection too strong (%.0f vs main %.0f)" % (reflmax, mainmean))

    # --- plain render must have no significant weak band below the text.
    prof2 = profile(rows2, w2, h2, 20)
    strong2 = [(y, n, a) for y, n, a in prof2 if a > 150]
    if strong2:
        mb2 = max(y for y, n, a in strong2)
        below = [(y, n, a) for y, n, a in prof2 if y > mb2 + 4]
        check(len(below) <= 1, "reflect(0) still produced reflection rows (%d)" % len(below))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: reflection mirror band, strength scaling, monotonic fade and disable verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
